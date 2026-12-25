/** Handling for variable declaration nodes
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"

#include <stdio.h>
#include <string.h>
#include <assert.h>

// Create a new name declaraction node
VarDclNode *newVarDclNode(Name *namesym, uint16_t tag, INode *perm) {
    VarDclNode *name;
    newNode(name, VarDclNode, tag);
    name->vtype = unknownType;
    name->namesym = namesym;
    name->perm = perm;
    name->value = NULL;
    name->scope = 0;
    name->index = 0;
    name->llvmvar = NULL;
    name->fold = NULL;
    dclInfoInit(&name->dclinfo);
    name->flowtempflags = 0;
    name->flowindex = 0;
    name->flowdepth = 0;
    name->flowtracked = 0;
    name->flowlend = 0;
    name->nuses = 0;
    name->nwrites = 0;
    name->userlocal = 0;
    name->valuechecked = 0;
    name->keepsborrow = 0;
    name->vouched = 0;
    name->hollowed = NULL;
    name->hollowall = NULL;
    name->hollowuse = NULL;
    name->llvmflag = NULL;
    return name;
}

// Create a new name declaraction node
VarDclNode *newVarDclFull(Name *namesym, uint16_t tag, INode *type, INode *perm, INode *val) {
    VarDclNode *name;
    newNode(name, VarDclNode, tag);
    name->vtype = type;
    name->namesym = namesym;
    name->perm = perm;
    name->value = val;
    name->scope = 0;
    name->index = 0;
    name->llvmvar = NULL;
    name->fold = NULL;
    dclInfoInit(&name->dclinfo);
    name->flowtempflags = 0;
    name->flowindex = 0;
    name->flowdepth = 0;
    name->flowtracked = 0;
    name->flowlend = 0;
    name->nuses = 0;
    name->nwrites = 0;
    name->userlocal = 0;
    name->valuechecked = 0;
    name->keepsborrow = 0;
    name->vouched = 0;
    name->hollowed = NULL;
    name->hollowall = NULL;
    name->hollowuse = NULL;
    name->llvmflag = NULL;
    return name;
}

// The copy of a variable declaration, before its type and value are copied: they
// still point at the original's. Split from filling it in so a generic type's
// clone can bind a static's copy before any body that may name it is copied
// (cloneStructNode).
VarDclNode *cloneVarDclShell(VarDclNode *node) {
    VarDclNode *newnode = memAllocBlk(sizeof(VarDclNode));
    memcpy(newnode, node, sizeof(VarDclNode));
    // A clone is unchecked however far along the node it was copied from got.
    // memcpy carries the type check marks with everything else, and a clone that
    // kept them would be skipped by the guard in inodeTypeCheck.
    newnode->flags &= 0xffff - (TypeChecked | TypeChecking);
    // What flow finds of the copy is the copy's own (VarLendSeen)
    newnode->flowlend = 0;
    newnode->nuses = 0;
    newnode->nwrites = 0;
    return newnode;
}

// Copy the original's type and value into its shell, and re-point every later
// use of the original at the copy
void cloneVarDclFill(CloneState *cstate, VarDclNode *newnode, VarDclNode *node) {
    newnode->vtype = cloneNode(cstate, node->vtype);
    newnode->value = cloneNode(cstate, node->value);
    cloneDclSetMap((INode*)node, (INode*)newnode);
}

// Create a new variable dcl node that is a copy of an existing one
INode *cloneVarDclNode(CloneState *cstate, VarDclNode *node) {
    VarDclNode *newnode = cloneVarDclShell(node);
    cloneVarDclFill(cstate, newnode, node);
    return (INode*)newnode;
}

// Serialize a variable node
void varDclPrint(VarDclNode *name) {
    if (name->flags & FlagStatic)
        inodeFprint("static ");
    inodePrintNode((INode*)name->perm);
    inodeFprint(" %s", &name->namesym->namestr);
    dclInfoPrint((INode*)name);
    inodeFprint(" ");
    inodePrintNode(name->vtype);
    if (name->value) {
        inodeFprint(" = ");
        if (name->value->tag == BlockTag)
            inodePrintNL();
        inodePrintNode(name->value);
    }
}

// Enable name resolution of local variables
void varDclNameRes(NameResState *pstate, VarDclNode *name) {
    inodeNameRes(pstate, (INode**)&name->perm);
    if (name->vtype)
        inodeNameRes(pstate, &name->vtype);

    // Name resolve value before hooking the variable name (so it cannot point to itself)
    if (name->value) {
        // (A closure that names the variable it is the value of is told it cannot call itself)
        Name *svdeclaring = pstate->declaring;
        pstate->declaring = name->namesym;
        inodeNameRes(pstate, &name->value);
        pstate->declaring = svdeclaring;
    }

    // A name of 'let a, b = values;' is hooked by the assignment that gives it its value, once
    // that value is resolved (varDclHook)
    if (name->flags & FlagDestructDcl) {
        name->scope = pstate->scope;
        return;
    }

    // Variable declaration within a block is a local variable
    if (pstate->scope > 0)
        varDclHook(pstate, name);
}

// Make a local variable's name the one its block's names mean from here, unless the block already
// has a name by that
void varDclHook(NameResState *pstate, VarDclNode *name) {
    if (name->namesym->node && pstate->scope == ((VarDclNode*)name->namesym->node)->scope) {
        errorMsgNode((INode *)name, ErrorDupName, "Name is already defined. Only one allowed.");
        errorMsgNode((INode*)name->namesym->node, ErrorDupName, "This is the conflicting definition for that name.");
    }
    else {
        name->scope = pstate->scope;
        // Add name to global name table (containing block will unhook it later)
        nametblHookNode(name->namesym, (INode*)name);
    }
}

// *********************
// Temporaries an initializer extends
//
// A temporary dies at the end of the statement that made it (flow.c,
// "Temporaries"), except where Rust's rule extends it to the end of the
// enclosing block: what a borrow in an extending position of a local's
// initializer borrows ('let r = &make();', '&make().x', '&*makeOwner()'), and
// the owner such an initializer lends where a borrow is wanted ('let r &R =
// makeOwner();', read as Rust's '&*'). The initializer is an extending
// position, and so, recursively, are the operand of an extending borrow or
// recast and each element of an extending tuple, array or variant literal
// ('Some(..)'), and the final expression of a block in one, and so of an
// 'if''s or a 'match''s arm, as Rust 2024 extends them; a place an extending
// borrow reaches extends the value it is part of, or that its owner is
// reached through. A call's arguments, a method's receiver, a block's other
// statements and a construction's arguments ('H(..)') are not extending:
// a temporary there ends with its statement, and a borrow of it held past
// that is refused (flowpath.c).
//
// An extended temporary becomes a hidden local of the block, declared just
// before the statement and initialized with the temporary's expression, so it
// has all a local has: its end at the block's end, its drop flag, the loans
// rooted in it, the lifetime a borrow of it has. One extended from a block's
// final expression is declared there holding nothing, and given its value
// where the temporary ran, just before that final expression: on the paths
// through that arm only, which its drop flag follows. A borrow of a place rooted in
// a temporary is made a borrow of such a local as it is type checked
// (varDclExtendTemp, from borrowTypeCheck), before anything shows whether it
// is extending; the walk here keeps it if it is, and the statement's end puts
// it back where it was if not ('id(&make())', 'id(&*makeOwner())'): a
// temporary of the statement, which a borrow may point at until its end.
//
// A hidden local runs where its declaration is, before the statement: so an
// element of a literal that runs before an extended temporary, and is not a
// constant, becomes a hidden local too, ahead of it, keeping the order the
// statement runs in.
// *********************

void varDclExtendBegin(TypeCheckState *pstate, VarDclExtend *ext, VarDclNode *var) {
    memset(ext, 0, sizeof(VarDclExtend));
    ext->outer = pstate->extend;
    ext->var = var;
    pstate->extend = ext;
}

// The temporary at 'slot' made a hidden local of the block: its declaration,
// which takes the expression, and a name use of it in its place. Nothing but
// the borrow reaches it, so it is 'uni', and lends whatever the borrow asks
// ('&mut make()', '&uni make()').
static VarDclNode *varDclHide(VarDclExtend *ext, INode **slot) {
    INode *exp = *slot;
    VarDclNode *var = newVarDclFull(tempLocalName, VarDclTag, ((IExpNode *)exp)->vtype,
        (INode *)uniPerm, exp);
    inodeLexCopy((INode *)var, exp);
    var->scope = ext->var->scope;
    // Its value is checked already, and a second check would lower it again
    var->flags |= TypeChecked;
    *slot = newNameUseFromDclNode((INode *)var, exp);
    return var;
}

int varDclExtendTemp(TypeCheckState *pstate, INode **slot) {
    VarDclExtend *ext = pstate->extend;
    if (ext == NULL)
        return 0;
    if (ext->ntemps == ext->tempcap) {
        uint32_t cap = ext->tempcap ? ext->tempcap << 1 : 4;
        VarDclTemp *temps = (VarDclTemp *)memAllocBlk(cap * sizeof(VarDclTemp));
        if (ext->ntemps)
            memcpy(temps, ext->temps, ext->ntemps * sizeof(VarDclTemp));
        ext->temps = temps;
        ext->tempcap = cap;
    }
    VarDclTemp *temp = &ext->temps[ext->ntemps++];
    temp->slot = slot;
    temp->kept = 0;
    temp->var = varDclHide(ext, slot);
    return 1;
}

// The hidden local 'node' names, made by a borrow in this statement, or NULL
static VarDclTemp *varDclTempOf(VarDclExtend *ext, INode *node) {
    if (!isNameUseNode(node))
        return NULL;
    INode *dcl = ((NameUseNode *)node)->dclnode;
    for (uint32_t i = 0; i < ext->ntemps; ++i) {
        if ((INode *)ext->temps[i].var == dcl)
            return &ext->temps[i];
    }
    return NULL;
}

// An element of a literal has run, and is still in place: if a hidden local
// is declared after it, it becomes one too
static void varDclExtendPend(VarDclExtend *ext, INode **elemp) {
    if (litIsLiteral(*elemp))
        return;
    if (ext->npending == ext->pendcap) {
        uint32_t cap = ext->pendcap ? ext->pendcap << 1 : 4;
        INode ***pending = (INode ***)memAllocBlk(cap * sizeof(INode **));
        if (ext->npending)
            memcpy(pending, ext->pending, ext->npending * sizeof(INode **));
        ext->pending = pending;
        ext->pendcap = cap;
    }
    ext->pending[ext->npending++] = elemp;
}

// A hidden local is declared: after what ran before it. Within a block's
// final expression, which runs on some paths only, or after the block's other
// statements, it is declared before the statement holding nothing, and given
// its value where the temporary ran: just before that final expression, after
// what ran there before it. Where a path does not give it one, its drop flag
// says so, as for any local given its value on some paths.
static void varDclExtendEmit(VarDclExtend *ext, VarDclNode *var) {
    if (ext->hoisted == NULL)
        ext->hoisted = newNodes(4);
    Nodes **runs = &ext->hoisted;
    if (ext->inblock) {
        if (ext->tail == NULL)
            ext->tail = newNodes(4);
        runs = &ext->tail;
    }
    if (ext->npending) {
        for (uint32_t i = 0; i < ext->npending; ++i)
            nodesAdd(runs, (INode *)varDclHide(ext, ext->pending[i]));
        ext->ran += ext->npending;
        ext->npending = 0;
        ++ext->flushes;
    }
    ++ext->ran;
    if (!ext->inblock) {
        nodesAdd(&ext->hoisted, (INode *)var);
        return;
    }
    INode *value = var->value;
    var->value = NULL;
    nodesAdd(&ext->hoisted, (INode *)var);
    AssignNode *init = newAssignNode(NormalAssign, newNameUseFromDclNode((INode *)var, value), value);
    inodeLexCopy((INode *)init, value);
    init->vtype = ((IExpNode *)value)->vtype;
    nodesAdd(&ext->tail, (INode *)init);
}

// The expression a hidden local was made of, when 'node' names one in this
// statement; else 'node'. For a use of the temporary that takes its value as it
// stands, in place of a borrow of the local: the hidden local is then never
// declared, as for any the statement's end puts back.
INode *varDclTempValue(TypeCheckState *pstate, INode *node) {
    VarDclExtend *ext = pstate->extend;
    VarDclTemp *temp = ext ? varDclTempOf(ext, node) : NULL;
    return temp ? temp->var->value : node;
}

int varDclHoistBefore(TypeCheckState *pstate, VarDclNode *var, VarDclNode *hidden) {
    VarDclExtend *ext = pstate->extend;
    if (ext == NULL || ext->var != var)
        return 0;
    if (ext->hoisted == NULL)
        ext->hoisted = newNodes(4);
    nodesAdd(&ext->hoisted, (INode *)hidden);
    return 1;
}

static void varDclExtendExp(VarDclExtend *ext, INode **nodep);

// A hidden local extended: first what its own value extends. What its value
// ran after the last of those stays in it, run as it is declared.
static void varDclExtendKeep(VarDclExtend *ext, VarDclNode *var) {
    uint32_t mark = ext->npending;
    uint32_t flushes = ext->flushes;
    varDclExtendExp(ext, &var->value);
    ext->npending = ext->flushes == flushes ? mark : 0;
    varDclExtendEmit(ext, var);
}

static void varDclExtendArgs(VarDclExtend *ext, Nodes *args) {
    INode **argsp;
    uint32_t cnt;
    for (nodesFor(args, cnt, argsp))
        varDclExtendPend(ext, argsp);
}

// The place an extending borrow reaches, or part of one: the temporary it is
// rooted in is extended
static void varDclExtendPlace(VarDclExtend *ext, INode **nodep) {
    INode *node = *nodep;
    VarDclTemp *temp = varDclTempOf(ext, node);
    if (temp) {
        if (!temp->kept) {
            temp->kept = 1;
            varDclExtendKeep(ext, temp->var);
        }
        return;
    }
    switch (node->tag) {
    case FldAccessTag:
        varDclExtendPlace(ext, &((FnCallNode *)node)->objfn);
        return;
    case ArrIndexTag:
        varDclExtendPlace(ext, &((FnCallNode *)node)->objfn);
        varDclExtendArgs(ext, ((FnCallNode *)node)->args);
        return;
    case DerefTag:
        varDclExtendPlace(ext, &((StarNode *)node)->vtexp);
        return;
    case CastTag:
        if (!(node->flags & FlagConvert))
            varDclExtendPlace(ext, &((CastNode *)node)->exp);
        return;
    // Read through: '&*&make()'
    case BorrowTag:
    case ArrayBorrowTag:
        varDclExtendExp(ext, nodep);
        return;
    default:
        return;
    }
}

// Does this recast lend an owning reference as a borrowed one ('let r &R =
// owner'), a borrow of what it owns?
static int varDclLendsOwner(CastNode *cast) {
    if (cast->flags & FlagConvert)
        return 0;
    RefNode *to = (RefNode *)iexpGetTypeDcl((INode *)cast);
    RefNode *from = (RefNode *)iexpGetTypeDcl(cast->exp);
    return (to->tag == RefTag || to->tag == VirtRefTag) && from->tag == to->tag
        && itypeGetTypeDcl(to->region) == borrowRef && itypeGetTypeDcl(from->region) != borrowRef;
}

// An extending position of the initializer
static void varDclExtendExp(VarDclExtend *ext, INode **nodep) {
    INode *node = *nodep;
    switch (node->tag) {
    case BorrowTag:
    case ArrayBorrowTag:
        varDclExtendPlace(ext, &((RefNode *)node)->vtexp);
        return;
    // '&v[i]', checked as an index through the borrow '&v' (borrowReassocIndex)
    case ArrIndexTag:
        if (node->flags & FlagBorrow) {
            varDclExtendExp(ext, &((FnCallNode *)node)->objfn);
            varDclExtendArgs(ext, ((FnCallNode *)node)->args);
        }
        return;
    case CastTag:
    {
        CastNode *cast = (CastNode *)node;
        if (varDclLendsOwner(cast)) {
            INode **temp = borrowTempRoot(&cast->exp);
            if (temp) {
                varDclExtendKeep(ext, varDclHide(ext, temp));
                // A borrow of a local now: the lifetime is the block's
                cast->vtype = iexpCoerceType(cast->exp, iexpGetTypeDcl((INode *)cast));
            }
        }
        else if (!(node->flags & FlagConvert))
            varDclExtendExp(ext, &cast->exp);
        return;
    }
    case VTupleTag:
    case ArrayLitTag:
    case TypeLitTag:
    {
        // A variant's literal ('Some(x)'), not a construction ('H(x)')
        if (node->tag == TypeLitTag && !(node->flags & FlagIndex))
            return;
        Nodes *elems = node->tag == VTupleTag ? ((TupleNode *)node)->elems
            : node->tag == ArrayLitTag ? ((ArrayNode *)node)->elems : ((FnCallNode *)node)->args;
        INode **elemp;
        uint32_t cnt;
        for (nodesFor(elems, cnt, elemp)) {
            INode **valp = (*elemp)->tag == NamedValTag ? &((NamedValNode *)*elemp)->val : elemp;
            uint32_t ran = ext->ran;
            varDclExtendExp(ext, valp);
            if (ext->ran == ran)
                varDclExtendPend(ext, valp);
        }
        return;
    }
    // A block's final expression, and so each arm of an 'if' or a 'match' (a
    // block whose final expression is an 'if'), as Rust 2024 extends them.
    // What it extends is given its value there (varDclExtendEmit).
    case BlockTag:
    {
        BlockNode *blk = (BlockNode *)node;
        if ((blk->flags & FlagLoop) || blk->stmts->used == 0 || !isExpNode(nodesLast(blk->stmts)))
            return;
        // Its code stays where it is, so what ran before it here is no
        // reason to move what runs after it ('ran')
        uint8_t svinblock = ext->inblock;
        uint32_t svran = ext->ran;
        Nodes *svtail = ext->tail;
        INode ***svpending = ext->pending;
        uint32_t svnpending = ext->npending;
        uint32_t svpendcap = ext->pendcap;
        ext->inblock = 1;
        ext->tail = NULL;
        ext->pending = NULL;
        ext->npending = 0;
        ext->pendcap = 0;
        varDclExtendExp(ext, &nodesLast(blk->stmts));
        if (ext->tail) {
            INode **nodesp;
            uint32_t cnt;
            for (nodesFor(ext->tail, cnt, nodesp))
                nodesInsert(&blk->stmts, *nodesp, blk->stmts->used - 1);
        }
        ext->inblock = svinblock;
        ext->ran = svran;
        ext->tail = svtail;
        ext->pending = svpending;
        ext->npending = svnpending;
        ext->pendcap = svpendcap;
        return;
    }
    case IfTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((IfNode *)node)->condblk, cnt, nodesp)) {
            nodesp++; cnt--;
            varDclExtendExp(ext, nodesp);
        }
        return;
    }
    default:
        return;
    }
}

// Walk the initializer's extending positions, in the order they run
static void varDclExtend(VarDclExtend *ext, INode **valuep) {
    varDclExtendExp(ext, valuep);
    ext->npending = 0;
}

// The values of a declaration of several names, 'let a, b = &f(), &g();', are one
// initializer: each element is an extending position, as the elements of a tuple
// a single name is given are
void varDclExtendInit(TypeCheckState *pstate, INode **valuep) {
    if (pstate->extend)
        varDclExtend(pstate->extend, valuep);
}

Nodes *varDclExtendEnd(TypeCheckState *pstate, VarDclExtend *ext) {
    pstate->extend = ext->outer;
    for (uint32_t i = 0; i < ext->ntemps; ++i) {
        VarDclTemp *temp = &ext->temps[i];
        if (!temp->kept)
            *temp->slot = temp->var->value;
    }
    return ext->hoisted;
}

// A variable holds its type by value: rule 4's report site
static void varDclSizeCheck(TypeCheckState *pstate, INode *node, void *extra) {
    VarDclNode *name = (VarDclNode *)node;
    // A variable whose initializer was refused (a tuple of types, Error 1044) has no type to size
    if (name->vtype == NULL)
        return;
    // 'Self' in an open trait's requirement stands for whichever type meets it, which
    // has a size (a default is checked in each implementer, with Self repointed to it).
    // What has no size is the trait itself, so a virtual reference to such a trait
    // is refused where it is made (a use of Self other than '&<Self')
    if (isNameUseNode(name->vtype) && ((NameUseNode*)name->vtype)->namesym == selfTypeName) {
        INode *selfdcl = itypeGetTypeDcl(name->vtype);
        if (selfdcl->tag == StructTag && (selfdcl->flags & TraitType)
            && !(selfdcl->flags & (EnumType | SameSize | HasTagField)))
            return;
    }
    INode *nosizeroot;
    char *nosize = itypeNoSizeCause(name->vtype, &nosizeroot);
    if (nosize) {
        errorMsgNode((INode*)name, ErrorNoSize, "Variable %s cannot be held by value: %s %s.",
            &name->namesym->namestr, itypeName(nosizeroot), nosize);
        itypeNoSizeExplain(name->vtype);
    }
}

// A '@workgroup' global is GPU memory its workgroup's invocations share, as a
// kernel's buffer is memory a dispatch's share: it holds what a buffer may
// (fnDclComputeData), on every target, so that the CPU and the GPU agree on one
// source. Nothing finalizes a workgroup's copy, which none of that needs.
static void varDclWorkgroupCheck(TypeCheckState *pstate, INode *node, void *extra) {
    VarDclNode *name = (VarDclNode *)node;
    char path[256];
    snprintf(path, sizeof(path), "%s", &name->namesym->namestr);
    const char *why = fnDclComputeData(name->vtype, path, sizeof(path));
    if (why)
        errorMsgNode((INode *)name, ErrorWorkgroupData,
            "'%s' is %s. A '@workgroup' global holds what a GPU's invocations share: 32-bit numbers (i32, u32, f32), Atomic[u32] and Atomic[i32], and structs and fixed arrays of them.",
            path, why);
    else if (itypeNeedsFinal(name->vtype))
        errorMsgNode((INode *)name, ErrorWorkgroupData,
            "'@workgroup' global %s's type needs finalizing, and nothing finalizes a workgroup's copy as its workgroup ends.",
            &name->namesym->namestr);
}

// A global's type must be Shareable (Jon 4 Nov): every thread may name a global
// at once, and every program is taken to have threads. So a global is a 'let'
// of a Shareable type (itypeNotShareableWhy, the test a 'parallel each' asks of
// an outside value and an 'Arc[imm, T]' of its T), a 'var' of an atomic or a
// lock type (reached only through synchronized operations: globalSyncType),
// '@threadlocal' (one copy per thread) or '@workgroup' (trusted). Any other
// 'var' is refused whatever it holds. Each module global is noted as type check
// meets it and judged once type check has finished, when every struct is laid
// out (globalShareCheckAll). A module-level 'static' and a static in a struct
// body are module globals and are judged, and so is a function's static (rule 1:
// statics, in a function or a struct, are globals).
static VarDclNode **globalShareNotes = NULL;
static uint32_t globalShareCnt = 0;
static uint32_t globalShareMax = 0;

static void globalShareNote(VarDclNode *var) {
    if (globalShareCnt == globalShareMax) {
        uint32_t newmax = globalShareMax ? globalShareMax * 2 : 256;
        VarDclNode **notes = (VarDclNode **)memAllocBlk(newmax * sizeof(VarDclNode *));
        if (globalShareCnt)
            memcpy(notes, globalShareNotes, globalShareCnt * sizeof(VarDclNode *));
        globalShareNotes = notes;
        globalShareMax = newmax;
    }
    globalShareNotes[globalShareCnt++] = var;
}

// Is a plain 'var' of this type reached only through synchronized operations
// (WI shareable-globals, rule 3: atomics, locks, actor handles)? An atomic
// value, a lock and an actor's handle are; an array or tuple is when every
// element is; a struct is when every field is, or is an immutable (a 'let')
// field whose type a 'let' global may have (itypeNotShareableWhy), so that a
// struct with an atomic beside a plain mutable field is not, nor is one with a
// 'let' field holding a single-thread owner. An enum never is: its tag is
// written by a plain '=', which no synchronized operation reaches, so a
// variant's payload, an atomic's included, would be rewritten under a reader.
// Its remedy is a lock holding the enum ('Mutex[Option[T]]') or a value set in
// setup (row 970).
static int globalSyncType(INode *type) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? globalSyncType(itypeGetTypeDcl(type)) : 0;
    case AliasDclTag:
        return globalSyncType(((AliasDclNode *)type)->target);
    case ArrayTag:
        return globalSyncType(arrayElemType(type));
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (!globalSyncType(*nodesp))
                return 0;
        }
        return 1;
    }
    case StructTag: {
        StructNode *strnode = (StructNode *)type;
        if (strnode->flags & EnumType)
            return 0;
        if (structDeclaresTrait(strnode, atomicValueTrait) || structDeclaresTrait(strnode, lockPermTrait)
            || actorOfHandle(type) != NULL || actorTraitOfHandle(type) != NULL)
            return 1;
        INode **nodesp;
        uint32_t cnt;
        int fields = 0;
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            if ((*nodesp)->tag != FieldDclTag)
                continue;
            FieldDclNode *field = (FieldDclNode *)*nodesp;
            ++fields;
            if (itypeGetTypeDcl(field->perm) == (INode *)immPerm) {
                char path[256];
                if (itypeNotShareableWhy(field->vtype, 1, path, sizeof(path)))
                    return 0;
                continue;
            }
            if (!globalSyncType(field->vtype))
                return 0;
        }
        return fields > 0;
    }
    default:
        return 0;
    }
}

// A whole-value store into a plain 'var' global, made outside its module's
// 'init' (assignGlobalStoreNote). Rule 3: a plain '=' on such a global is not
// one of the synchronized operations it is reached through. Judged only where
// the declaration is accepted, so a global already refused draws no second error
typedef struct {
    INode *lval;
    VarDclNode *var;
} GlobalStore;
static GlobalStore *globalStores = NULL;
static uint32_t globalStoreCnt = 0;
static uint32_t globalStoreMax = 0;

void globalStoreNote(INode *lval, VarDclNode *var) {
    if (globalStoreCnt == globalStoreMax) {
        uint32_t newmax = globalStoreMax ? globalStoreMax * 2 : 64;
        GlobalStore *notes = (GlobalStore *)memAllocBlk(newmax * sizeof(GlobalStore));
        if (globalStoreCnt)
            memcpy(notes, globalStores, globalStoreCnt * sizeof(GlobalStore));
        globalStores = notes;
        globalStoreMax = newmax;
    }
    globalStores[globalStoreCnt].lval = lval;
    globalStores[globalStoreCnt].var = var;
    ++globalStoreCnt;
}

static void globalStoreCheckAll() {
    uint32_t cnt = globalStoreCnt;
    globalStoreCnt = 0;
    for (uint32_t i = 0; i < cnt; ++i) {
        VarDclNode *var = globalStores[i].var;
        if (var->vtype == NULL || var->vtype == unknownType || var->vtype == errorType
            || !globalSyncType(var->vtype))
            continue;
        errorMsgNode(globalStores[i].lval, ErrorGlobalShare,
            "This stores a whole value into the 'var' global %s, which every thread may reach at once, and a plain '=' is not one of the synchronized operations (an atomic's own, a lock's) that such a global is reached through. A global is set once, in the module's 'init'; change what it holds through its own operations.",
            &var->namesym->namestr);
    }
}

void globalShareCheckAll() {
    globalStoreCheckAll();
    uint32_t cnt = globalShareCnt;
    globalShareCnt = 0;
    for (uint32_t i = 0; i < cnt; ++i) {
        VarDclNode *var = globalShareNotes[i];
        if (var->vtype == NULL || var->vtype == unknownType || var->vtype == errorType
            || (var->dclinfo.facts & (DclThreadLocal | DclWorkgroup)))
            continue;
        char *name = &var->namesym->namestr;
        char typename[256] = "";
        itypeSpellCat(typename, sizeof(typename), var->vtype, 0);
        if (itypeGetTypeDcl(var->perm) != (INode *)immPerm) {
            if (globalSyncType(var->vtype))
                continue;
            INode *held = itypeGetTypeDcl(var->vtype);
            if (held && held->tag == StructTag && (((StructNode *)held)->flags & EnumType)) {
                errorMsgNode((INode *)var, ErrorGlobalShare,
                    "Global %s (%s) is a plain 'var' of an enum, and every thread may reach a global at once: an enum's tag is written by a plain '=', which no synchronized operation reaches, whatever its variants hold. Hold it in a lock ('Arc[Mutex, %s]') or set it once in setup as a 'let'; or make it '@threadlocal' (one copy per thread).",
                    name, typename, typename);
                continue;
            }
            errorMsgNode((INode *)var, ErrorGlobalShare,
                "Global %s (%s) is a plain 'var', and every thread may reach a global at once (every program is taken to have threads). A global is a 'let' of a Shareable type, a 'var' of an atomic or a lock, '@threadlocal' (one copy per thread) or '@workgroup'. A value known only after the program has started belongs to the object it describes, and is handed down as state.",
                name, typename);
            continue;
        }
        char path[256];
        INode *culprit = itypeNotShareableWhy(var->vtype, 1, path, sizeof(path));
        if (culprit == NULL)
            continue;
        char reason[512] = "", culpritname[256] = "";
        genericNotShareableReason(culprit, 1, reason, sizeof(reason));
        itypeSpellCat(culpritname, sizeof(culpritname), culprit, 0);
        errorMsgNode((INode *)var, ErrorGlobalShare,
            "Global %s's type %s is not Shareable, and every thread may reach a global at once: %s is %s, %s. A global is a 'let' of a Shareable type, a 'var' of an atomic or a lock, '@threadlocal' (one copy per thread) or '@workgroup'.",
            name, typename, path[0] ? path : "it", culpritname, reason);
    }
}

// A 'let' global made by 'Atomic[T].of(c)', with c a constant, is the Atomic of
// that constant: the call is replaced by the type literal it builds, 'Atomic[T](c)',
// so the global's initializer holds c, in memory that stays writable, and no
// setup stores it at start-up. Core's 'of' is the one function this is done for;
// the field is private outside core, which only the compiler bypasses here. Any
// other argument leaves the call a setup.
static int vardclAtomicOfLit(VarDclNode *name) {
    if (name->scope != 0 || name->value == NULL
        || name->value->tag != FnCallTag)
        return 0;
    FnCallNode *call = (FnCallNode*)name->value;
    INode *callee = call->objfn;
    if (callee && isNameUseNode(callee))
        callee = nameUseGetDcl((NameUseNode*)callee);
    if (callee == NULL || callee->tag != FnDclTag || ((FnDclNode*)callee)->namesym != ofName
        || call->args == NULL || call->args->used != 1 || call->vtype == NULL || !isTypeNode(call->vtype))
        return 0;
    INode *owner = ((FnDclNode*)callee)->dclinfo.owner;
    INode *atype = itypeGetTypeDcl(call->vtype);
    if (owner != atype || atype->tag != StructTag || !structDeclaresTrait((StructNode*)atype, atomicValueTrait))
        return 0;
    if (!litFoldConst(&nodesGet(call->args, 0)))
        return 0;
    call->tag = TypeLitTag;
    call->objfn = call->vtype;
    call->methfld = NULL;
    return 1;
}

// Type check variable against its initial value
void varDclTypeCheck(TypeCheckState *pstate, VarDclNode *name) {
    // What a global's or a static's value refers to is made (fnbody.h)
    if (name->scope == 0)
        fnBodyRoot((INode*)name);
    // Rule 3: the declared type is established before anything that could read
    // this variable is checked. Checking it can lay out a type for the first
    // time -- the instance 'Box[Svc]' a global is declared with -- and the last
    // layout to finish works the members queue, which could hold a method that
    // reads this global (Svc's own, among them). Held as a layout in flight, the
    // queue is worked only once the type is in place, so such a use reads the
    // instance rather than the generic call it was written as. As for a
    // function's signature (fnDclTypeCheck); see compiler/c/doc/phases/type-check.md,
    // "Layout before members".
    structLayoutEnter();
    itypeTypeCheck(pstate, (INode**)&name->perm);
    int typed = itypeTypeCheck(pstate, &name->vtype);
    // Every function can reach a global: whether one holds a collection decides
    // what a call made while a borrow of it is held must be asked (reshape.h).
    // The members queued by that layout are checked first (structLayoutExit): the
    // module's own of them note it themselves (modDemandGlobals)
    int global = typed && (name->scope == 0 || (name->flags & FlagStatic));
    if (global)
        reshapeGlobalUnderWay(name);
    structLayoutExit();
    if (typed == 0)
        return;
    if (global)
        reshapeNoteGlobal(name);

    // A function's static is owned by the function, which is what its symbol is
    // spelled after and what keeps two functions' statics of one name apart. An
    // inline function's body is copied into every caller, so a static in it
    // would be one copy per call site rather than one for all: refused.
    if ((name->flags & FlagStatic) && name->scope > 0 && pstate->fn) {
        if (pstate->fn->flags & FlagInline)
            errorMsgNode((INode*)name, ErrorBadStatic,
                "A static in an inline function would be one copy per call site, not one shared copy.");
        if (name->dclinfo.owner == NULL)
            dclInfoJoin((INode*)name, (INode*)pstate->fn);
    }

    // A parameter holding a borrowed reference holds one of the caller's, whose
    // lifetime is the caller band (1). Its declared type is shared, so it takes
    // a copy scoped so: what it points at is then the caller's however it is
    // reached, and a return or a store reads that from the type. A borrow of the
    // parameter itself is the function's (iexpGetLvalInfo). One whose type
    // names ''static' holds a global borrow, and keeps the global lifetime.
    if (name->scope == 1) {
        INode *vtypedcl = itypeGetTypeDcl(name->vtype);
        if (iexpIsBorrowType(vtypedcl) && !lifeIsStatic(vtypedcl))
            name->vtype = iexpScopedBorrowType(vtypedcl, name->vtype, 1);
    }

    // A local's declared type names only invariant lifetimes its function's
    // signature does
    if (name->scope >= 2 && name->vtype != unknownType)
        lifeBrandKnown(name->vtype, (INode*)name);

    // A pattern that binds a variant declared as a type binds its contents: the
    // matched value goes into a local declared before this one, which this one
    // reads them from. A binding that could not be made leaves no value and the
    // error type, the pattern's own report being the only one.
    if (name->value && name->value->tag == CastTag && (name->value->flags & FlagMatchBind))
        castBindProject(pstate, name);

    // An initializer need not be specified, but if not, it must have a declared type
    if (name->value == NULL) {
        if (name->vtype == unknownType) {
            // A name of 'let a, b = values;' has the type of the value it is given: its assignment
            // sets that and checks the declaration then (assignDestructInfer)
            if (name->flags & FlagDestructDcl)
                return;
            errorMsgNode((INode*)name, ErrorNoType, "Declared name must specify a type or value");
            return;
        }
    }
    // Type check the initialization value
    else {
        // Verify that declared type and initial value type match
        // A parameter's default that is a string literal for a type declaring
        // 'fromLiteral' ('&Path', or 'Path') stays the literal: each call that
        // takes the default makes the temporary, or the value, itself, as it does
        // for a literal written as the argument (fnCallFinalizeArgs). A default
        // is a constant, and a temporary has no statement of its own here.
        int matches;
        int deferred = 0;
        if (name->scope == 1 && !(name->flags & FlagStatic) && name->value->tag == StringLitTag
            && name->vtype != unknownType) {
            inodeTypeCheck(pstate, &name->value, name->vtype);
            deferred = slitDefaultDeferred(name->value, name->vtype);
            matches = deferred ? 1 : iexpCheckedCoerceIn(pstate, name->vtype, &name->value);
        }
        // A checked tree is not checked again: a call in it is already lowered
        else if (name->valuechecked)
            matches = iexpCheckedCoerceIn(pstate, name->vtype, &name->value);
        else
            matches = name->scope >= 2 ? iexpTypeCheckCoerceLocal(pstate, name->vtype, &name->value)
                : iexpTypeCheckCoerceStated(pstate, name->vtype, &name->value);
        // A macro's plain argument is bound to its '&T' parameter by lending, as a
        // call's is, so the macro that lending picked takes it
        if (!matches && (name->flags & FlagMacroBind) && borrowLendMatches(name->value, name->vtype))
            matches = borrowLendArg(pstate, &name->value, name->vtype);
        // A temporary the initializer extends becomes a hidden local of the block
        if (matches && pstate->extend && pstate->extend->var == name && !(name->flags & FlagStatic))
            varDclExtend(pstate->extend, &name->value);
        if (!matches) {
            int whycode;
            char *why = isExpNode(name->value) ? fnSigCallRefusal(((IExpNode*)name->value)->vtype, name->vtype, &whycode) : NULL;
            char privwhy[400];
            if (why) {
                if (whycode != ErrorNotShapeKeeping
                        || !fnSigAnyErrorRefusal(name->value, pstate->fn, ((IExpNode*)name->value)->vtype, name->vtype))
                    fnSigRefusalMsg(name->value, whycode, why);
            }
            // A macro's plain argument, bound to its parameter: said of the parameter
            else if (name->flags & FlagMacroBind)
                macroArgTypeRefused(name->value, name->namesym, 0, name->vtype);
            else if (isExpNode(name->value)
                && structPrivateRefWhy(privwhy, sizeof(privwhy), ((IExpNode*)name->value)->vtype, name->vtype))
                errorMsgNode(name->value, ErrorPrivateMatch,
                    "Initialization value's type does not match variable's declared type.%s", privwhy);
            else if (isExpNode(name->value)
                && structDefaultRefWhy(privwhy, sizeof(privwhy), ((IExpNode*)name->value)->vtype, name->vtype))
                errorMsgNode(name->value, ErrorInvType,
                    "Initialization value's type does not match variable's declared type.%s", privwhy);
            else {
                char types[460];
                errorMsgNode(name->value, ErrorInvType, "Initialization value's type does not match variable's declared type%s%s",
                    iexpImmBorrowHint(name->value, name->vtype),
                    iexpSizeTypes(types, sizeof(types), name->value, name->vtype));
            }
        }
        else if (name->vtype == unknownType) {
            // A local of the type its initializer has, a '&uni' reference held
            // in a place, borrows from it as a local of the declared type does
            if (name->scope >= 2 && !(name->flags & FlagStatic) && isExpNode(name->value)) {
                if (borrowUniReborrows(name->value, iexpGetTypeDcl(name->value)))
                    borrowUniReborrow(&name->value, iexpGetTypeDcl(name->value));
                else if (nameIsMatchHolder(name->namesym) || name->namesym->namestr == '-')
                    borrowUniHeldLook(&name->value);
            }
            name->vtype = ((IExpNode *)name->value)->vtype;
            // A 'var' one that starts as a variant holds its enum, so another variant can follow.
            // Not a pattern's binding, which is the matched value's own storage under its
            // variant's name, nor a variable the compiler makes (its name starts with '-').
            // Not a global or a static either: globals are held (the 12 Oct globals hold),
            // so a global keeps the type its initializer has
            if (name->scope >= 1 && !(name->flags & FlagStatic)
                && !(name->value->tag == CastTag && (name->value->flags & FlagMatchBind))
                && name->namesym != anonName && (&name->namesym->namestr)[0] != '-') {
                INode *enumtype = iexpMutDclEnum(name->perm, &name->value);
                if (enumtype)
                    name->vtype = enumtype;
            }
        }
        // A declared borrowed-reference type is a shared node carrying no
        // lifetime, so the variable takes a copy of it scoped as its initializer
        // is, as an undeclared one takes the initializer's own scoped type:
        // returning or storing it is then judged by what it was borrowed from
        else if (!deferred && isExpNode(name->value)) {
            INode *vtypedcl = itypeGetTypeDcl(name->vtype);
            INode *scoped = iexpCoerceType(name->value, vtypedcl);
            if (scoped != vtypedcl)
                name->vtype = scoped;
        }
        // Global variables, function parameters and statics require literal
        // initializers: the value is the storage's initializer, written once
        // before anything runs. A parameter may default to 'srcFile()' or
        // 'srcLine()' too, each a constant where each call taking it is
        // (fnCallFinalizeArgs). An expression of constants is folded into the
        // one it computes (litFoldConst). A 'let' global given any other value
        // is a setup, which its module runs before its 'init' (modAddSetup).
        if ((name->scope <= 1 || (name->flags & FlagStatic)) && !litFoldConst(&name->value)
            && !(name->scope == 1 && !(name->flags & FlagStatic) && intrinsicIsSrcDefault(name->value))
            && !vardclAtomicOfLit(name)
            && !modAddSetup(name)) {
            // A local of the block that gives a global its value (scope 1 reached with no
            // function around, where a parameter's scope is 0 here) is no global: it is a
            // local of the setup that runs the block, and may be started by any value.
            // Whether the block is run at all is the global's to say, and it says so
            // below it (a 'var' global's value must be a literal), so nothing is
            // reported at the local
            if (name->scope == 1 && !(name->flags & FlagStatic) && pstate->fn == NULL && pstate->scope >= 1) {
            }
            else
                errorMsgNode((INode*)name, ErrorNotLit, "Variable may only be initialized with a literal value.");
        }
    }

    // The variable the parser names '-using' holds what a pattern's function gave back, and a
    // binding takes the payload of an Option. Anything else is reported here, ahead of the
    // binding's own reports, and the variable is left with the error type
    if (name->value && name->namesym && name->namesym->namesz > 6 && memcmp(&name->namesym->namestr, "-using", 6) == 0
        && name->vtype != unknownType && name->vtype != errorType) {
        INode *given = itypeGetTypeDcl(name->vtype);
        if (given->tag != StructTag || ((StructNode*)given)->namesym != optionName) {
            errorMsgNode(name->value, ErrorUsingForm,
                "A 'using' pattern that binds is a function giving an Option, whose payload is bound, and this one does not. A function giving a bool only tests: 'case using f()'.");
            name->vtype = errorType;
            return;
        }
    }

    // A local declared with a variant of its enum is that variant until it changes
    // (narrow.h)
    if (name->value && name->scope >= 2 && !(name->flags & FlagStatic) && name->vtype != errorType)
        narrowDeclared(name);

    // A global or a static is found by no collector, so it may not hold a
    // traced reference (judged once every type is laid out)
    // A global or a static must also be Shareable (globalShareCheckAll)
    if (name->scope == 0 || (name->flags & FlagStatic)) {
        regionTracedGlobalNote(name);
        globalShareNote(name);
    }
    // A local or a parameter is a root: the collector finds what it holds by its
    // type's trace (judged once every type is laid out)
    else
        regionTracedRootNote(name);

    // A variable holds its type by value, so that type has to be able to say how
    // large it is. A parameter of a function reference's signature, checked as
    // a reference's target while a layout is in flight, asks once that type is
    // laid out: a reference does not demand what it points at.
    if (structTargetDeferring())
        structDeferCheck(pstate, varDclSizeCheck, (INode*)name, NULL);
    else
        varDclSizeCheck(pstate, (INode*)name, NULL);
    if (name->dclinfo.facts & DclWorkgroup) {
        if (structTargetDeferring())
            structDeferCheck(pstate, varDclWorkgroupCheck, (INode*)name, NULL);
        else
            varDclWorkgroupCheck(pstate, (INode*)name, NULL);
    }
}

// Perform data flow analysis
void varDclFlow(FlowState *fstate, VarDclNode **vardclnode) {
    // A static is not the block's to release: its storage outlives every call,
    // and its literal initializer moves nothing. It holds a value from the
    // start, as a global does, which the parser already recorded.
    if ((*vardclnode)->flags & FlagStatic)
        return;
    flowAddVar(*vardclnode);
    // The temporary an operator changing its operand in place borrows it
    // through ('x += 1', 'v <- (a, b)') is the operator's own, as a method's
    // receiver is, and holds nothing past it
    if ((*vardclnode)->namesym != tempName)
        flowGateHolder(fstate, (*vardclnode)->vtype);
    if ((*vardclnode)->value) {
        // A '<-' with several entries makes each of them while its temporary
        // holds the receiver's borrow: that borrow waits, as a method
        // receiver's does, to the end of the operator's block (blockFlow):
        // 'l[0] <- 1, {l = List[T](); 5}'. (A compound assignment's temporary
        // is flowGateCompound's.)
        int keeps = (*vardclnode)->keepsborrow;
        if (keeps)
            flowGateOperandNext(fstate, (*vardclnode)->value);
        flowLoadValue(fstate, &((*vardclnode)->value));
        flowHandleMoveOrCopyLast(&((*vardclnode)->value));  // initialization copies/moves value
        if (keeps)
            flowGateOperand(fstate, (*vardclnode)->value);
        (*vardclnode)->flowtempflags |= VarInitialized;
    }
    else if (!((*vardclnode)->flowtempflags & VarInitialized))
        flowDropTrackUninit(*vardclnode);
}
