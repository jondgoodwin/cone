/** 'each' over something that is not a numeric range, and its lowering
 * @file
 *
 * See each.h for the shape the parser builds and the loops this lowers it to.
 *
 * The lowering is built after name resolution, so every name it uses is bound
 * here (a hidden variable's uses point at its declaration, and a break at its
 * loop), and every variable it declares is given the scope its place in the
 * block tree has: the block this lowers (S), the loop in it (S + 1), the block
 * of a pass variable's initializer (S + 2) and the arm in that (S + 3).
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"

// A use of a variable the lowering declared, positioned on lexnode
static INode *eachUse(VarDclNode *var, INode *lexnode) {
    NameUseNode *use = newNameUseNode(var->namesym);
    inodeLexCopy((INode*)use, lexnode);
    use->dclnode = (INode*)var;
    return (INode*)use;
}

// A variable the lowering declares: no name the reader can write
static VarDclNode *eachVar(PermNode *perm, INode *val, uint16_t scope, INode *lexnode) {
    VarDclNode *var = newVarDclFull(anonName, VarDclTag, unknownType, (INode*)perm, val);
    inodeLexCopy((INode*)var, lexnode);
    var->scope = scope;
    return var;
}

// 'recv.name()'
static FnCallNode *eachCall(INode *recv, Name *name, INode *lexnode) {
    FnCallNode *call = newFnCallLower(lexnode, recv, 1);
    call->methfld = (INode*)newMemberUseNode(name);
    inodeLexCopy(call->methfld, lexnode);
    return call;
}

// 'recv.name', a field
static FnCallNode *eachField(INode *recv, Name *name, INode *lexnode) {
    FnCallNode *access = newFnCallLower(lexnode, recv, 0);
    access->methfld = (INode*)newMemberUseNode(name);
    inodeLexCopy(access->methfld, lexnode);
    return access;
}

// 'recv.k', a tuple's element
static FnCallNode *eachTupleElem(INode *recv, uint64_t k, INode *lexnode) {
    FnCallNode *access = newFnCallLower(lexnode, recv, 0);
    access->methfld = (INode*)newULitNode(k, (INode*)usizeType);
    inodeLexCopy(access->methfld, lexnode);
    return access;
}

// '*ref'
static INode *eachDeref(INode *ref, INode *lexnode) {
    StarNode *deref = newStarNode(DerefTag);
    inodeLexCopy((INode*)deref, lexnode);
    deref->vtexp = ref;
    return (INode*)deref;
}

// 'break', leaving 'loop'
static INode *eachBreak(BlockNode *loop, INode *lexnode) {
    BreakRetNode *brk = newBreakNode();
    inodeLexCopy((INode*)brk, lexnode);
    brk->exp = (INode*)newNilLitNode();
    inodeLexCopy(brk->exp, lexnode);
    brk->block = loop;
    return (INode*)brk;
}

// The block the loop leaves through when it has run out: its 'else', which ends
// in the break that carries its value out, or a block holding just that break
static BlockNode *eachLeave(BlockNode *loop, BlockNode *elseblk, INode *lexnode) {
    if (elseblk != NULL)
        return elseblk;
    BlockNode *leave = newBlockNode();
    inodeLexCopy((INode*)leave, lexnode);
    nodesAdd(&leave->stmts, eachBreak(loop, lexnode));
    return leave;
}

// 'if cond {break}', leaving 'loop'; or, given the loop's 'else', 'if cond {...}'
static INode *eachBreakIf(INode *cond, BlockNode *loop, BlockNode *elseblk, INode *lexnode) {
    BlockNode *ifblk = eachLeave(loop, elseblk, lexnode);
    IfNode *ifnode = newIfNode();
    inodeLexCopy((INode*)ifnode, lexnode);
    nodesAdd(&ifnode->condblk, cond);
    nodesAdd(&ifnode->condblk, (INode*)ifblk);
    return (INode*)ifnode;
}

// The value of the cursor's next(), taken out of its Option, or a break out of
// the loop when there is none: what 'match' de-sugars to (parseMatch,
// parseBoundMatch), with the matched value held in a variable of the block that
// is the initializer:
//   { let m = cursor.next();
//     if m is Some { let s = [Some]m; s } else if m is None { break } }
// 'scope' is that block's.
//
// A cursor of a generator that ends with a value answers core's GeneratorStep
// instead: 'Yielded' is the item, and anything else leaves the loop, through its
// 'else' where there is one (eachEndBind gives its 'let end'):
//   { let m = cursor.next();
//     if m is Yielded { let s = [Yielded]m; s } else { break } }

// A test of the matched step, 'm is Name'
static CastNode *eachIsStep(VarDclNode *matched, Name *name, INode **patternp, INode *lexnode) {
    NameUseNode *pattern = newNameUseFromLex(name, lexnode);
    castPatternMark((INode*)pattern);
    CastNode *is = newIsNode(eachUse(matched, lexnode), (INode*)pattern);
    inodeLexCopy((INode*)is, lexnode);
    if (patternp)
        *patternp = (INode*)pattern;
    return is;
}

// A block binding what the matched variant holds, in a variable of its own, and
// answering it. The 'is' test and the conversion binding the variable share one
// type node, whose name is looked up among the matched value's variants. The
// binding has a name of its own (one the reader cannot write), unlike the
// matched value's variable: a move out of it is marked where it happens, as a
// named binding's is, and that mark is what tells the matched value's drop flag
static BlockNode *eachBindStep(VarDclNode *matched, INode *pattern, uint16_t scope, VarDclNode **boundp, INode *lexnode) {
    CastNode *cast = newConvCastNode(eachUse(matched, lexnode), pattern);
    inodeLexCopy((INode*)cast, lexnode);
    cast->flags |= FlagMatchBind;
    static Name *boundName = NULL;
    if (boundName == NULL)
        boundName = nametblFind("-some", 5);
    VarDclNode *bound = eachVar(immPerm, (INode*)cast, scope, lexnode);
    bound->namesym = boundName;
    BlockNode *arm = newBlockNode();
    inodeLexCopy((INode*)arm, lexnode);
    nodesAdd(&arm->stmts, (INode*)bound);
    if (boundp)
        *boundp = bound;
    else
        // The variant is declared as a type, so the binding holds the value itself
        nodesAdd(&arm->stmts, eachUse(bound, lexnode));
    return arm;
}

static INode *eachVariant(INode *enumdcl, Name *name);

// Give an 'else let end' its value, from the step the walk stopped on: the
// Option of what an 'Ended' holds, 'None' for a walk that stopped without one
//   let end = if m is Ended { let e = [Ended]m; Some(e) } else { None };
static void eachEndBind(TypeCheckState *pstate, BlockNode *elseblk, VarDclNode *matched, INode *stepenum, uint16_t scope, INode *lexnode) {
    VarDclNode *end = (VarDclNode*)nodesGet(elseblk->stmts, 0);
    Name *endedName = nametblFind("Ended", 5);
    INode *ended = eachVariant(stepenum, endedName);
    FieldDclNode *held = ended ? structTypeVariantField((StructNode*)ended) : NULL;
    ModuleNode *core = dclInfoGetModule(stepenum);
    INode *optiondcl = core ? namespaceFind(&core->namespace, optionName) : NULL;
    if (held == NULL || optiondcl == NULL) {
        errorUnreachable(lexnode, "a generator's step with no 'Ended' to bind, or a core with no Option");
        return;
    }
    // Option[E]
    FnCallNode *optuse = newFnCallNode(newNameUseFromDclNode(optiondcl, lexnode), 1);
    optuse->flags |= FlagIndex;
    inodeLexCopy((INode*)optuse, lexnode);
    nodesAdd(&optuse->args, held->vtype);
    INode *opttype = (INode*)optuse;
    if (itypeTypeCheck(pstate, &opttype) == 0)
        return;
    INode *option = itypeGetTypeDcl(opttype);
    INode *some = eachVariant(option, someName);
    INode *none = eachVariant(option, noneName);
    if (some == NULL || none == NULL) {
        errorUnreachable(lexnode, "an Option with no Some or None");
        return;
    }

    INode *isendedpat;
    CastNode *isended = eachIsStep(matched, endedName, &isendedpat, lexnode);
    VarDclNode *bound;
    BlockNode *arm = eachBindStep(matched, isendedpat, scope, &bound, lexnode);
    nodesAdd(&arm->stmts, propagateWrap((StructNode*)some, eachUse(bound, lexnode), lexnode));
    BlockNode *other = newBlockNode();
    inodeLexCopy((INode*)other, lexnode);
    nodesAdd(&other->stmts, propagateWrap((StructNode*)none, NULL, lexnode));

    IfNode *ifnode = newIfNode();
    inodeLexCopy((INode*)ifnode, lexnode);
    nodesAdd(&ifnode->condblk, (INode*)isended);
    nodesAdd(&ifnode->condblk, (INode*)arm);
    nodesAdd(&ifnode->condblk, elseCond);
    nodesAdd(&ifnode->condblk, (INode*)other);
    end->vtype = opttype;
    end->value = (INode*)ifnode;
}

static INode *eachNextItem(TypeCheckState *pstate, INode *cursor, BlockNode *loop, BlockNode *elseblk, uint16_t scope, int awaited, INode *stepenum, INode *lexnode) {
    BlockNode *blk = newBlockNode();
    inodeLexCopy((INode*)blk, lexnode);
    INode *step = (INode*)eachCall(cursor, nextName, lexnode);
    if (awaited) {
        AwaitNode *wait = newAwaitNode();
        inodeLexCopy((INode*)wait, lexnode);
        wait->exp = step;
        step = (INode*)wait;
    }
    VarDclNode *matched = eachVar(immPerm, step, scope, lexnode);
    nodesAdd(&blk->stmts, (INode*)matched);

    if (stepenum != NULL) {
        INode *pattern;
        CastNode *isitem = eachIsStep(matched, nametblFind("Yielded", 7), &pattern, lexnode);
        BlockNode *item = eachBindStep(matched, pattern, (uint16_t)(scope + 1), NULL, lexnode);
        BlockNode *over = eachLeave(loop, elseblk, lexnode);
        if (elseblk != NULL && (elseblk->flags & FlagElseEnd))
            eachEndBind(pstate, elseblk, matched, stepenum, (uint16_t)(scope + 2), lexnode);
        IfNode *ifstep = newIfNode();
        inodeLexCopy((INode*)ifstep, lexnode);
        nodesAdd(&ifstep->condblk, (INode*)isitem);
        nodesAdd(&ifstep->condblk, (INode*)item);
        nodesAdd(&ifstep->condblk, elseCond);
        nodesAdd(&ifstep->condblk, (INode*)over);
        nodesAdd(&blk->stmts, (INode*)ifstep);
        return (INode*)blk;
    }

    // The 'is' test and the conversion binding the variable share one type node,
    // whose name is looked up among the matched Option's variants
    NameUseNode *some = newNameUseFromLex(someName, lexnode);
    castPatternMark((INode*)some);
    CastNode *issome = newIsNode(eachUse(matched, lexnode), (INode*)some);
    inodeLexCopy((INode*)issome, lexnode);
    CastNode *cast = newConvCastNode(eachUse(matched, lexnode), (INode*)some);
    inodeLexCopy((INode*)cast, lexnode);
    cast->flags |= FlagMatchBind;
    // The binding has a name of its own (one the reader cannot write), unlike the
    // matched value's variable: a move out of it is marked where it happens, as a
    // named binding's is, and that mark is what tells the matched value's drop flag
    static Name *boundName = NULL;
    if (boundName == NULL)
        boundName = nametblFind("-some", 5);
    VarDclNode *bound = eachVar(immPerm, (INode*)cast, (uint16_t)(scope + 1), lexnode);
    bound->namesym = boundName;
    BlockNode *arm = newBlockNode();
    inodeLexCopy((INode*)arm, lexnode);
    nodesAdd(&arm->stmts, (INode*)bound);
    // 'Some' is declared as a type, so the binding holds the item itself
    nodesAdd(&arm->stmts, eachUse(bound, lexnode));

    NameUseNode *none = newNameUseFromLex(noneName, lexnode);
    castPatternMark((INode*)none);
    CastNode *isnone = newIsNode(eachUse(matched, lexnode), (INode*)none);
    inodeLexCopy((INode*)isnone, lexnode);
    BlockNode *leave = eachLeave(loop, elseblk, lexnode);

    IfNode *ifnode = newIfNode();
    inodeLexCopy((INode*)ifnode, lexnode);
    nodesAdd(&ifnode->condblk, (INode*)issome);
    nodesAdd(&ifnode->condblk, (INode*)arm);
    nodesAdd(&ifnode->condblk, (INode*)isnone);
    nodesAdd(&ifnode->condblk, (INode*)leave);
    nodesAdd(&blk->stmts, (INode*)ifnode);
    return (INode*)blk;
}

// Is this a place that can be named again and again, evaluating nothing but
// the names on its way? A cursor held in one is advanced where it is.
static int eachStablePlace(INode *node) {
    if (isNameUseNode(node))
        return nameUseNames(node, VarDclTag);
    switch (node->tag) {
    case FldAccessTag:
        return eachStablePlace(((FnCallNode*)node)->objfn);
    case DerefTag:
        return eachStablePlace(((StarNode*)node)->vtexp);
    default:
        return 0;
    }
}

// Is this a place that checking a second time leaves as it is? A checked field
// or element is complete, and a name or a dereference of one is checked again
// without being lowered again. Any other expression (a call, say) is lowered by
// its check, so the lowering that follows the source's must use the node the
// check left once, in the variable that holds it.
static int eachRecheckable(INode *node) {
    if (!iexpIsLval(node))
        return 0;
    if (isNameUseNode(node))
        return nameUseNames(node, VarDclTag);
    switch (node->tag) {
    case FldAccessTag:
    case ArrIndexTag:
        return 1;
    case DerefTag:
        return eachRecheckable(((StarNode*)node)->vtexp);
    default:
        return 0;
    }
}

// Is this type an instance of the struct of this name that core declares?
int eachIsCore(INode *type, char *name, size_t len) {
    if (type->tag != StructTag || ((StructNode*)type)->namesym != nametblFind(name, (uint32_t)len))
        return 0;
    ModuleNode *mod = dclInfoGetModule(type);
    return mod != NULL && mod->namesym == nametblFind("core", 4);
}

// Does the type declare a method of this name?
static int eachHasMethod(INode *type, Name *name) {
    return isMethodType(type) && iNsTypeFindFnField((INsTypeNode*)type, name) != NULL;
}

// The one method of this name a type declares, or NULL for none or several
static FnDclNode *eachMethod(INode *type, Name *name) {
    if (!isMethodType(type))
        return NULL;
    INode *fn = iNsTypeFindFnField((INsTypeNode*)type, name);
    return fn != NULL && fn->tag == FnDclTag ? (FnDclNode*)fn : NULL;
}

// The type a method answers, its declaration, or NULL where the signature is
// not settled enough to say
static INode *eachAnswer(FnDclNode *fn) {
    fnSigDemand(fn);
    if (fn->vtype == NULL || fn->vtype->tag != FnSigTag)
        return NULL;
    INode *ret = ((FnSigNode*)fn->vtype)->rettype;
    if (ret == NULL || ret->tag == FnCallTag || ret == unknownType)
        return NULL;
    return itypeGetTypeDcl(ret);
}

// The variant of this name among an enum's variants, or NULL
static INode *eachVariant(INode *enumdcl, Name *name) {
    if (enumdcl->tag != StructTag || !(enumdcl->flags & EnumType) || ((StructNode*)enumdcl)->derived == NULL)
        return NULL;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(((StructNode*)enumdcl)->derived, cnt, nodesp)) {
        if (((StructNode*)*nodesp)->namesym == name)
            return *nodesp;
    }
    return NULL;
}

// What the cursor's 'next' gives, and whether the loop can take it: the payload
// of the Option it answers, which 'nvars' variables are to hold, one as it is
// and several as the elements of a tuple. Answers 0 having said why not. Sets
// *itemp to the payload's type where it could be read, and leaves it NULL where
// the signature is not settled enough to say (the loop is then built, and what
// is wrong shows where it is checked).
static int eachCheckItem(INode *cursortype, uint32_t nvars, INode *lexnode, INode *varnode, INode **itemp, INode **stepp) {
    *itemp = NULL;
    *stepp = NULL;
    FnDclNode *nextfn = eachMethod(cursortype, nextName);
    INode *answer = nextfn ? eachAnswer(nextfn) : NULL;
    // A signature not settled yet is settled here: which kind of step the cursor
    // answers decides how the loop is built
    if (nextfn != NULL && answer == NULL) {
        fnCallDemandCandidates((INode*)nextfn);
        answer = eachAnswer(nextfn);
    }
    if (answer == NULL)
        return 1;
    // A generator that ends with a value answers core's GeneratorStep
    int ending = answer->tag == StructTag && eachIsCore(answer, "GeneratorStep", 13);
    if (ending)
        *stepp = answer;
    INode *some = eachVariant(answer, ending ? nametblFind("Yielded", 7) : someName);
    if (some == NULL || (!ending && eachVariant(answer, noneName) == NULL)) {
        errorMsgNode(lexnode, ErrorEachItem,
            "A cursor's 'next' answers an Option, 'Some' item or 'None' when there are no more, and the 'next' of %s answers %s.",
            itypeName(cursortype), itypeName(answer));
        return 0;
    }
    FieldDclNode *field = some->tag == StructTag ? structTypeVariantField((StructNode*)some) : NULL;
    if (field == NULL)
        return 1;
    INode *item = itypeGetTypeDcl(field->vtype);
    if (item == NULL || item == unknownType || item == errorType || item->tag == FnCallTag)
        return 1;
    *itemp = item;
    if (nvars > 1 && (item->tag != TTupleTag || ((TupleNode*)item)->elems->used != nvars)) {
        errorMsgNode(varnode, ErrorEachItem,
            "With %d variables each item must be a tuple of %d, and the items %s gives are %s.",
            (int)nvars, (int)nvars, itypeName(cursortype), itypeName(item));
        return 0;
    }
    return 1;
}

// How many variables the reader declared: the loop's leading declarations that
// have neither a value nor a type, which a declaration in the body cannot be
static uint32_t eachVarCount(BlockNode *loop) {
    uint32_t n = 0;
    while (n < loop->stmts->used) {
        INode *stmt = nodesGet(loop->stmts, n);
        if (stmt->tag != VarDclTag || ((VarDclNode*)stmt)->value != NULL
            || ((VarDclNode*)stmt)->vtype != unknownType || (stmt->flags & FlagDestructDcl))
            break;
        ++n;
    }
    return n;
}

// The pass's variables take the pass's item: one variable is the item, and
// several unpack a tuple item through a variable of the pass's own.
// 'item' builds the item's expression. 'scope' is the loop's.
static void eachBindVars(BlockNode *loop, uint32_t nvars, INode *item, uint16_t scope, INode *lexnode, int movetuple) {
    if (nvars == 1) {
        ((VarDclNode*)nodesGet(loop->stmts, 0))->value = item;
        return;
    }
    if (movetuple) {
        // A tuple item that moves is taken apart by the assignment 'k, v = item', which moves
        // each element into its variable (a tuple holds no field to move out of)
        TupleNode *targets = newTupleNode((int)nvars);
        targets->tag = VTupleTag;
        inodeLexCopy((INode*)targets, lexnode);
        for (uint32_t k = 0; k < nvars; ++k) {
            VarDclNode *var = (VarDclNode*)nodesGet(loop->stmts, k);
            var->flags |= FlagDestructDcl;
            NameUseNode *use = newNameUseNode(var->namesym);
            inodeLexCopy((INode*)use, lexnode);
            use->dclnode = (INode*)var;
            nodesAdd(&targets->elems, (INode*)use);
        }
        AssignNode *assign = newAssignNode(NormalAssign, (INode*)targets, item);
        inodeLexCopy((INode*)assign, lexnode);
        assign->flags |= FlagDestructAssign;
        nodesInsert(&loop->stmts, (INode*)assign, nvars);
        return;
    }
    VarDclNode *whole = eachVar(immPerm, item, scope, lexnode);
    nodesInsert(&loop->stmts, (INode*)whole, 0);
    for (uint32_t k = 0; k < nvars; ++k) {
        VarDclNode *var = (VarDclNode*)nodesGet(loop->stmts, k + 1);
        var->value = (INode*)eachTupleElem(eachUse(whole, lexnode), k, (INode*)var);
    }
}

static Name *eachDrainName() {
    static Name *name = NULL;
    if (name == NULL)
        name = nametblFind("drain", 5);
    return name;
}

// The variables an 'each' consumed, so that a later use of one can say what happened
static INode **eachMoved = NULL;
static uint32_t eachMovedCnt = 0, eachMovedCap = 0;

int eachMovedVar(INode *dcl) {
    for (uint32_t i = 0; i < eachMovedCnt; ++i)
        if (eachMoved[i] == dcl)
            return 1;
    return 0;
}

// The variable at the root of a source that an 'each' takes the items out of
static void eachMarkMoved(INode *src) {
    while (src->tag == FldAccessTag || src->tag == ArrIndexTag)
        src = ((FnCallNode*)src)->objfn;
    if (!isNameUseNode(src) || ((NameUseNode*)src)->dclnode == NULL || ((NameUseNode*)src)->dclnode->tag != VarDclTag)
        return;
    INode *dcl = ((NameUseNode*)src)->dclnode;
    if (eachMovedVar(dcl))
        return;
    if (eachMovedCnt == eachMovedCap) {
        eachMovedCap = eachMovedCap ? eachMovedCap * 2 : 16;
        eachMoved = realloc(eachMoved, eachMovedCap * sizeof(INode*));
    }
    eachMoved[eachMovedCnt++] = dcl;
}

// A source that is a name, fields named from one, or the dereference of either, as written
static int eachSpelled(INode *node, char *out, size_t size) {
    if (isNameUseNode(node)) {
        Name *name = ((NameUseNode*)node)->namesym;
        if (name == NULL || (size_t)name->namesz + 1 > size)
            return 0;
        memcpy(out, &name->namestr, name->namesz);
        out[name->namesz] = '\0';
        return 1;
    }
    // (a reference reached for a field is dereferenced for it by type check)
    if (node->tag == DerefTag)
        return eachSpelled(((StarNode*)node)->vtexp, out, size);
    if (node->tag == FldAccessTag) {
        FnCallNode *field = (FnCallNode*)node;
        Name *name = field->methfld && isNameUseNode(field->methfld) ? ((NameUseNode*)field->methfld)->namesym : NULL;
        if (name == NULL || !eachSpelled(field->objfn, out, size))
            return 0;
        size_t used = strlen(out);
        if (used + 1 + name->namesz + 1 > size)
            return 0;
        out[used] = '.';
        memcpy(out + used + 1, &name->namestr, name->namesz);
        out[used + 1 + name->namesz] = '\0';
        return 1;
    }
    return 0;
}

// A plain 'each' over what lies behind a borrow, whose items move
void eachBehindError(INode *src, INode *base, int refish) {
    char spelled[96];
    if (!eachSpelled(src, spelled, sizeof(spelled)))
        strcpy(spelled, "src");
    errorMsgNode(src, ErrorEachBehindBorrow,
        "An 'each' over %s hands out its items as 'let x = item' would, and these items move, which a borrow cannot give up. To walk them where they are, write 'each x in &%s%s'.",
        itypeName(base), refish ? "*" : "", spelled);
}

// For 'parallel each' over an array, slice or list that is not a written borrow: 0 when
// the item type is not settled or the source is borrowed, 1 when its items copy (each
// pass takes a copy), 2 when they move and the source is its own (refused: a parallel
// each does not consume), 3 when they move behind a borrow (refused)
int eachParallelKind(INode *src, INode *type, INode *base, int refish, int isslice, int isarray, int islent) {
    if (src->tag == BorrowTag || src->tag == ArrayBorrowTag || (src->flags & FlagBorrow))
        return 0;
    INode *celem = isslice ? ((RefNode*)type)->vtexp : isarray ? arrayElemType(base)
        : islent ? itypeLenBodyElem((INode*)structLentBody((StructNode*)base)) : NULL;
    celem = celem ? itypeGetTypeDcl(celem) : NULL;
    if (celem == NULL || celem == unknownType || celem == errorType)
        return 0;
    if (!itypeIsMove(celem))
        return 1;
    return refish || (iexpIsLval(src) && iexpPathThroughBorrow(src)) ? 3 : 2;
}

// A Deque, Set, Dict or OrderedDict of the collections package
static int eachBuiltinCollection(INode *base) {
    if (base->tag != StructTag)
        return 0;
    ModuleNode *mod = dclInfoGetModule(base);
    if (mod == NULL || mod->namesym != nametblFind("collections", 11))
        return 0;
    Name *n = ((StructNode*)base)->namesym;
    return n == nametblFind("Deque", 5) || n == nametblFind("Set", 3) || n == nametblFind("Dict", 4)
        || n == nametblFind("OrderedDict", 11);
}

INode *eachWrittenPerm(INode *src, INode *type) {
    // ('&mut s[a ..< b]' is a subslice index that carries the borrow: FlagBorrow)
    if ((src->tag != BorrowTag && src->tag != ArrayBorrowTag && !(src->tag == FnCallTag && (src->flags & FlagBorrow)))
        || (type->tag != RefTag && type->tag != ArrayRefTag))
        return NULL;
    INode *perm = itypeGetTypeDcl(((RefNode*)type)->perm);
    return perm == (INode*)mutPerm || perm == (INode*)uniPerm ? perm : NULL;
}

// The loop and the statements that make ready its source, once type check knows
// what the source is. The source has been checked as the initializer of its
// hidden variable (the first statement), which is how every other expression
// is: it is lowered there once, and the node it left is the one to use. Where
// the source is a place, the variable is dropped and the place used in its
// stead; where it is a value, the variable holds it for the loop.
void eachLower(TypeCheckState *pstate, BlockNode *outer) {
    outer->flags &= 0xFFFF - FlagEach;
    VarDclNode *srcdcl = (VarDclNode*)nodesGet(outer->stmts, 0);
    BlockNode *loop = (BlockNode*)nodesGet(outer->stmts, 1);
    INode *lexnode = (INode*)srcdcl;
    uint16_t scope = (uint16_t)pstate->scope;

    // The loop's 'else', when it has one, stands ahead of the reader's variables
    // (so that it cannot name them) as the block the loop leaves through; taken
    // out of the loop here to be put where the loop is left
    BlockNode *elseblk = NULL;
    INode *first = loop->stmts->used > 0 ? nodesGet(loop->stmts, 0) : NULL;
    if (first != NULL && first->tag == BlockTag && (first->flags & FlagLoopElse)) {
        elseblk = (BlockNode*)first;
        for (uint32_t i = 1; i < loop->stmts->used; ++i)
            nodesGet(loop->stmts, i - 1) = nodesGet(loop->stmts, i);
        --loop->stmts->used;
    }
    uint32_t nvars = eachVarCount(loop);

    // A source that has no value or no type ends the loop here: what the body
    // says of its variables could only repeat the one report
    INode *src = srcdcl->value;
    outer->stmts->used = 0;
    // (A source that is no expression, a type's name, was refused with the
    // variable that would hold it)
    if (src == NULL || inodeIsError(src) || !isExpNode(src))
        return;
    INode *type = iexpGetTypeDcl(src);
    if (type == errorType || type == unknownType)
        return;

    // A source written as a borrow with a permission that writes ('&mut l', '&uni l')
    // lends each item with that permission. A reference that is only a name (a
    // parameter) is no written borrow: it is walked as it always was.
    INode *writtenperm = eachWrittenPerm(src, type);

    // What kind of source: the type itself, or what a reference to it points at
    int isref = type->tag == RefTag || type->tag == VirtRefTag;
    INode *base = isref ? itypeGetTypeDcl(((RefNode*)type)->vtexp) : type;
    int isslice = type->tag == ArrayRefTag;
    int isarray = base->tag == ArrayTag;
    int hasnext = !isslice && !isarray && eachHasMethod(base, nextName);
    GenInfo *gen = hasnext && yieldAny() ? yieldGenOfStruct(base) : NULL;
    if ((outer->flags & FlagEachAwait) && !hasnext) {
        errorMsgNode(src, ErrorEachItem,
            "'await each' walks an async generator, which has a 'next' of its own: write 'each' for anything else.");
        return;
    }
    if (gen && gen->twoway) {
        errorMsgNode(src, ErrorEachItem,
            "'each' passes its cursor no input, and a two-way generator's 'next' needs one: walk it with a loop that calls 'next' with each input and matches the Option it answers.");
        return;
    }
    // A type that lends the array it holds (a list) is walked as that array, in
    // the counted loop of any slice: the cursor its 'iter' gives is for code that
    // is generic over cursors, and would walk it through an Option each pass
    Name *lentvia = NULL;
    if (!isslice && !isarray && !hasnext && base->tag == StructTag) {
        StructNode *lentbody = structLentBody((StructNode*)base);
        if (lentbody != NULL && itypeIsArrayBody((INode*)lentbody))
            lentvia = structLentVia((StructNode*)base);
    }
    int islent = lentvia != NULL;
    int hasiter = !isslice && !isarray && !hasnext && !islent && eachHasMethod(base, iterName);
    // A permission written asks the type for the cursor that has it, 'viewMut()' or
    // 'viewUni()', in place of 'iter()'; a type without one lends its items to be read
    Name *itername = iterName;
    if (hasiter && writtenperm != NULL) {
        Name *viewname = nametblFind(writtenperm == (INode*)uniPerm ? "viewUni" : "viewMut", 7);
        if (eachHasMethod(base, viewname))
            itername = viewname;
    }
    if (!isslice && !isarray && !islent && !hasnext && !hasiter) {
        errorMsgNode(src, ErrorNotIterable,
            "'each' walks a numeric range ('each i in 0 < n'), an array or a slice, something with a 'next' method, or something with an 'iter' method that gives one, and %s is none of those.",
            itypeName(type));
        return;
    }
    if ((isslice || isarray || islent) && nvars != 1) {
        errorMsgNode(nodesGet(loop->stmts, 0), ErrorNotIterable,
            "An array, a slice or a list gives one variable, a borrow of each element.");
        return;
    }
    int place = eachRecheckable(src);

    // A plain 'each' (a source that is not a written borrow) hands out each item as
    // 'let x = item' would: a copy where the item copies, the item itself where it
    // moves, which takes it out of the source and so consumes it. What cannot be
    // consumed (a reference, a slice, what lies behind a borrow) is refused, naming the
    // borrow to write. A written borrow, a cursor, and a type's own 'iter' are walked as
    // they were: they hand out what their cursor lends.
    int unwritten = src->tag != BorrowTag && src->tag != ArrayBorrowTag && !(src->flags & FlagBorrow);
    int refish = isref || isslice;
    int behind = unwritten && (refish || (iexpIsLval(src) && iexpPathThroughBorrow(src)));
    int copyelems = 0;
    int consumed = 0;
    Name *drainName = eachDrainName();
    if (unwritten && (isslice || isarray || islent)) {
        INode *celem = isslice ? ((RefNode*)type)->vtexp : isarray ? arrayElemType(base)
            : itypeLenBodyElem((INode*)structLentBody((StructNode*)base));
        celem = celem ? itypeGetTypeDcl(celem) : NULL;
        if (celem == NULL || celem == unknownType || celem == errorType)
            ;
        else if (!itypeIsMove(celem))
            copyelems = 1;
        else if (behind) {
            eachBehindError(src, base, refish);
            return;
        }
        else if (isarray || !eachHasMethod(base, drainName)) {
            char spelled[96];
            if (!eachSpelled(src, spelled, sizeof(spelled)))
                strcpy(spelled, "src");
            errorMsgNode(src, ErrorEachNoDrain,
                "%s holds items that move, and no cursor consumes an array yet: walk a borrow of it, '&%s', or move the items into a List first.",
                itypeName(base), spelled);
            return;
        }
        else {
            consumed = 1;
            place = 0;
            islent = 0;
            hasiter = 1;
            itername = drainName;
            eachMarkMoved(src);
        }
    }

    // The cursor a slice gives (core's ArrayIter, ArrayIndexed, and ArrayMutItems,
    // MutItemsIndexed which lend '&mut'), made for this loop, is the slice and a count
    // it starts from: walked as the slice is, by a counted loop, rather than through
    // its Option each pass. What is lent is what the cursor's own 'next' lends: '&'
    // for the first two, '&mut' for the last two
    int itemskind = 0;
    if (hasnext && !isref && !place) {
        if (nvars == 1 && eachIsCore(base, "ArrayIter", 9))
            itemskind = 1;
        else if (nvars == 2 && eachIsCore(base, "ArrayIndexed", 12))
            itemskind = 2;
        else if (nvars == 1 && eachIsCore(base, "ArrayMutItems", 13))
            itemskind = 3;
        else if (nvars == 2 && eachIsCore(base, "MutItemsIndexed", 15))
            itemskind = 4;
        else if (nvars == 1 && eachIsCore(base, "ArrayUniItems", 13))
            itemskind = 5;
    }

    // The cursor the loop walks, and what it gives, are checked before the loop
    // is built: what is wrong with either is said here, in the loop's terms,
    // rather than by the statements built from it
    INode *copyitem = NULL;
    INode *itemtype = NULL;     // what the cursor's 'next' gives, where its signature says
    INode *stepenum = NULL;     // the GeneratorStep it answers, of a generator that ends with a value
    for (int round = 0; (hasnext || hasiter) && !itemskind; ++round) {
        INode *cursortype = base;
        if (hasiter) {
            FnDclNode *iterfn = eachMethod(base, itername);
            INode *given = iterfn ? eachAnswer(iterfn) : NULL;
            if (given != NULL && (given->tag == RefTag || given->tag == VirtRefTag))
                given = itypeGetTypeDcl(((RefNode*)given)->vtexp);
            // The permission written reaches the items only if 'iter' takes the source with it
            if (writtenperm != NULL && iterfn != NULL && iterfn->vtype != NULL && iterfn->vtype->tag == FnSigTag
                && ((FnSigNode*)iterfn->vtype)->parms->used > 0) {
                INode *selftype = ((VarDclNode*)nodesGet(((FnSigNode*)iterfn->vtype)->parms, 0))->vtype;
                if (selftype->tag == RefTag && !permMatches(writtenperm, ((RefNode*)selftype)->perm)) {
                    errorMsgNode(src, ErrorEachBorrowPerm,
                        "%s lends its items to be read, and has none to change in place: walk '&' of it to read them.",
                        itypeName(base));
                    return;
                }
            }
            if (given != NULL && !eachHasMethod(given, nextName)) {
                errorMsgNode(src, ErrorEachItem,
                    "The 'iter' of %s gives %s, which has no 'next' method to take the items from.",
                    itypeName(base), itypeName(given));
                return;
            }
            cursortype = given;
        }
        INode *item = NULL;
        if (cursortype != NULL && !eachCheckItem(cursortype, nvars, src, nodesGet(loop->stmts, 0), &item, &stepenum))
            return;
        itemtype = item;
        // A Deque, Set, Dict or OrderedDict walked by a plain 'each' hands out each item as
        // 'let x = item' would: copied if it copies (the cursor lends '&T', or '(&K, &V)'),
        // otherwise taken out, which consumes the collection, so its 'drain' is walked instead
        if (round == 0 && unwritten && hasiter && item != NULL && eachBuiltinCollection(base)) {
            int anymove = 0;
            if (item->tag == TTupleTag) {
                Nodes *elems = ((TupleNode*)item)->elems;
                for (uint32_t e = 0; e < elems->used; ++e) {
                    INode *et = itypeGetTypeDcl(nodesGet(elems, e));
                    if (et->tag == RefTag && itypeIsMove(itypeGetTypeDcl(((RefNode*)et)->vtexp)))
                        anymove = 1;
                }
            }
            else if (item->tag == RefTag && itypeIsMove(itypeGetTypeDcl(((RefNode*)item)->vtexp)))
                anymove = 1;
            if (anymove) {
                if (behind) {
                    eachBehindError(src, base, refish);
                    return;
                }
                itername = eachDrainName();
                place = 0;
                eachMarkMoved(src);
                continue;
            }
            copyitem = item;
        }
        break;
    }

    // 'else let end' is what a generator that ends with a value ran out with
    if (stepenum == NULL && elseblk != NULL && (elseblk->flags & FlagElseEnd)) {
        errorMsgNode(nodesGet(elseblk->stmts, 0), ErrorEachEnd,
            "'else let' binds what a walk of a generator that ends with a value ('yields T ends E') ran out with, and %s ends with none: write a plain 'else'.",
            itypeName(type));
        return;
    }

    if (isslice || isarray || islent || itemskind) {
        // let s = [the slice]; var i = 0; loop { if i >= s.len {break}; let x = &s[i]; i++; ... }
        VarDclNode *slicedcl = srcdcl;
        INode *start = (INode*)newULitNodeTC(0, (INode*)usizeType);
        if (itemskind) {
            // The cursor's own slice and position, read once
            static Name *itemsName = NULL, *posName = NULL;
            if (itemsName == NULL) {
                itemsName = nametblFind("items", 5);
                posName = nametblFind("pos", 3);
            }
            nodesAdd(&outer->stmts, (INode*)srcdcl);
            FnCallNode *items = eachField(eachUse(srcdcl, lexnode), itemsName, lexnode);
            FnCallNode *pos = eachField(eachUse(srcdcl, lexnode), posName, lexnode);
            // ArrayUniItems keeps both private
            items->methfld->flags |= FlagCursorField;
            pos->methfld->flags |= FlagCursorField;
            slicedcl = eachVar(immPerm, (INode*)items, scope, lexnode);
            start = (INode*)pos;
        }
        else if (islent) {
            // The slice the type lends: its place's, or a value held first
            INode *owner = src;
            if (!place) {
                nodesAdd(&outer->stmts, (INode*)srcdcl);
                owner = eachUse(srcdcl, lexnode);
            }
            // A permission written asks the lending method for the slice that has it:
            // 'view' becomes 'viewMut' or 'viewUni'
            Name *lender = lentvia;
            if (writtenperm != NULL && lentvia == nametblFind("view", 4))
                lender = writtenperm == (INode*)uniPerm ? nametblFind("viewUni", 7) : nametblFind("viewMut", 7);
            slicedcl = eachVar(immPerm, (INode*)eachCall(owner, lender, lexnode), scope, lexnode);
        }
        else if (isarray) {
            // The array's place, lent as the slice of it; an array that is no place is held first
            INode *array = src;
            if (!place) {
                nodesAdd(&outer->stmts, (INode*)srcdcl);
                array = eachUse(srcdcl, lexnode);
            }
            if (isref)
                array = eachDeref(array, lexnode);
            slicedcl = eachVar(immPerm, NULL, scope, lexnode);
            slicedcl->value = (INode*)newRefNodeFull(ArrayBorrowTag, lexnode, borrowRef, writtenperm != NULL ? writtenperm : unknownType, array);
        }
        nodesAdd(&outer->stmts, (INode*)slicedcl);
        VarDclNode *index = eachVar(mutPerm, start, scope, lexnode);
        nodesAdd(&outer->stmts, (INode*)index);

        FnCallNode *done = newFnCallOpnameLower(lexnode, eachUse(index, lexnode), geName, 1);
        nodesAdd(&done->args, (INode*)eachField(eachUse(slicedcl, lexnode), lenName, lexnode));
        FnCallNode *elem = newFnCallLower(lexnode, eachUse(slicedcl, lexnode), 1);
        elem->flags |= FlagIndex;
        nodesAdd(&elem->args, eachUse(index, lexnode));
        // A slice that is mutable (what 'mutItems' gives) lends each element
        // mutably; any other lends it to be read
        INode *elemperm = unknownType;
        if ((isslice && permMatches((INode*)mutPerm, ((RefNode*)type)->perm)) || itemskind == 3 || itemskind == 4)
            elemperm = (INode*)mutPerm;
        else if (itemskind == 5)
            elemperm = (INode*)uniPerm;
        if (writtenperm != NULL && !itemskind)
            elemperm = writtenperm;
        RefNode *borrow = newRefNodeFull(BorrowTag, lexnode, borrowRef, elemperm, (INode*)elem);
        if (itemskind == 2 || itemskind == 4) {
            // The position is a copy of the count, the second variable the element's borrow
            ((VarDclNode*)nodesGet(loop->stmts, 0))->value = eachUse(index, lexnode);
            ((VarDclNode*)nodesGet(loop->stmts, 1))->value = (INode*)borrow;
        }
        else
            ((VarDclNode*)nodesGet(loop->stmts, 0))->value = copyelems ? (INode*)elem : (INode*)borrow;
        FnCallNode *step = newFnCallOpnameLower(lexnode, eachUse(index, lexnode), incrPostName, 0);
        step->flags |= FlagLvalOp;
        nodesInsert(&loop->stmts, (INode*)step, nvars);
        nodesInsert(&loop->stmts, eachBreakIf((INode*)done, loop, elseblk, lexnode), 0);
        nodesAdd(&outer->stmts, (INode*)loop);
        return;
    }

    // The cursor: what 'next' is called on
    INode *cursor;
    if (hasnext) {
        if (place && eachStablePlace(src))
            cursor = src;       // advanced where it is
        else if (place) {
            // A place that is not named again without evaluating something: borrowed once
            VarDclNode *lent = eachVar(immPerm, src, scope, lexnode);
            borrowMutRef(&lent->value, type, (INode*)mutPerm);
            nodesAdd(&outer->stmts, (INode*)lent);
            cursor = eachUse(lent, lexnode);
        }
        else {
            nodesAdd(&outer->stmts, (INode*)srcdcl);    // a value: held for the loop
            cursor = eachUse(srcdcl, lexnode);
        }
    }
    else {
        INode *owner = src;
        if (!place) {
            nodesAdd(&outer->stmts, (INode*)srcdcl);
            owner = eachUse(srcdcl, lexnode);
        }
        VarDclNode *cursordcl = eachVar(mutPerm, (INode*)eachCall(owner, itername, lexnode), scope, lexnode);
        nodesAdd(&outer->stmts, (INode*)cursordcl);
        cursor = eachUse(cursordcl, lexnode);
    }
    INode *nextitem = eachNextItem(pstate, cursor, loop, elseblk, (uint16_t)(scope + 2), (outer->flags & FlagEachAwait) != 0, stepenum, lexnode);
    if (copyitem != NULL && copyitem->tag == RefTag && nvars == 1)
        nextitem = eachDeref(nextitem, lexnode);
    if (copyitem != NULL && copyitem->tag == TTupleTag && nvars == 1) {
        // One variable takes the pair as a tuple of copies: '(*k, *v)'
        Nodes *elems = ((TupleNode*)copyitem)->elems;
        VarDclNode *whole = eachVar(immPerm, nextitem, (uint16_t)(scope + 1), lexnode);
        nodesInsert(&loop->stmts, (INode*)whole, 0);
        TupleNode *pair = newTupleNode((int)elems->used);
        pair->tag = VTupleTag;
        inodeLexCopy((INode*)pair, lexnode);
        for (uint32_t k = 0; k < elems->used; ++k)
            nodesAdd(&pair->elems, eachDeref((INode*)eachTupleElem(eachUse(whole, lexnode), k, lexnode), lexnode));
        ((VarDclNode*)nodesGet(loop->stmts, 1))->value = (INode*)pair;
    }
    else
        eachBindVars(loop, nvars, nextitem, (uint16_t)(scope + 1), lexnode,
            nvars > 1 && itemtype != NULL && copyitem == NULL && itypeIsMove(itemtype));
    if (copyitem != NULL && nvars > 1) {
        for (uint32_t k = 0; k < nvars; ++k) {
            VarDclNode *var = (VarDclNode*)nodesGet(loop->stmts, k + 1);
            var->value = eachDeref(var->value, lexnode);
        }
    }
    nodesAdd(&outer->stmts, (INode*)loop);
}

// The parser's hidden variables of a number range, '-first' and '-end'
// (parseEachLoop), found by their names in the first two statements of the
// range's block
static VarDclNode *eachRangeVar(BlockNode *outer, uint32_t at, char *name, size_t len) {
    if (outer->stmts->used <= at || nodesGet(outer->stmts, at)->tag != VarDclTag)
        return NULL;
    VarDclNode *var = (VarDclNode*)nodesGet(outer->stmts, at);
    return var->namesym == nametblFind(name, len) ? var : NULL;
}

int eachRangeFirstFollowsEnd(BlockNode *outer) {
    VarDclNode *first = eachRangeVar(outer, 0, "-first", 6);
    VarDclNode *end = first ? eachRangeVar(outer, 1, "-end", 4) : NULL;
    return end != NULL && first->value != NULL && litIsUntypedNumber(first->value) && first->vtype == unknownType;
}

void eachRangeFirstAdopt(BlockNode *outer) {
    VarDclNode *first = eachRangeVar(outer, 0, "-first", 6);
    VarDclNode *end = eachRangeVar(outer, 1, "-end", 4);
    if (first != NULL && end != NULL && end->vtype != NULL && end->vtype != unknownType)
        litAdoptBesideOperand(&first->value, end->vtype);
}

Name *eachRangeStepName = NULL;

void eachRangeNames() {
    if (eachRangeStepName == NULL)
        eachRangeStepName = nametblPrivate("rangestep'", 10);
}

// The step of a numeric range, which the parser could not build before the type of
// its counter was known (see each.h). The call is on the counter, with the range's
// first value and the count of steps so far, and the step after them when one was
// written. A float counter becomes 'x = first + n * step' ('first + n' with no step):
// computed from the first value, so a step of 0.1 taken ten times lands on 1.0
// and does not stop at the 0.9999999999999999 that adding it up reaches. Any other
// counter is stepped by the operator, 'x += step' or 'x++', which wraps at the
// type's extreme where the loop's own guard sees it (parseEachLoop). Returns 1 when
// the node has been replaced and checked, 0 when it is now that operator, to be checked
// as any other.
int eachRangeStepLower(TypeCheckState *pstate, FnCallNode **nodep) {
    FnCallNode *node = *nodep;
    Nodes *args = node->args;
    INode *step = args->used > 4 ? nodesGet(args, 4) : NULL;

    // The counter's declaration is an earlier statement of the block, checked already
    INode *counter = isNameUseNode(node->objfn) ? ((NameUseNode*)node->objfn)->dclnode : NULL;
    INode *type = NULL;
    if (counter != NULL && counter->tag == VarDclTag)
        type = itypeGetTypeDcl(((VarDclNode*)counter)->vtype);
    if (type != NULL && type->tag == FloatNbrTag) {
        INode *lexnode = (INode*)node;
        // The count as the counter's float type, 'f64.from(n)': the parser wrote the
        // conversion to each of the two, name resolved like any the reader writes
        INode *count = nodesGet(args, ((NbrNode*)type)->bits == 32 ? 2 : 3);
        if (step != NULL) {
            FnCallNode *scaled = newFnCallOpnameLower(lexnode, count, multName, 1);
            nodesAdd(&scaled->args, step);
            count = (INode*)scaled;
        }
        FnCallNode *sum = newFnCallOpnameLower(lexnode, nodesGet(args, 0), plusName, 1);
        nodesAdd(&sum->args, count);
        // (the target is a use of the counter under the counter's own name: an assignment
        // to the anonymous name discards its value)
        AssignNode *set = newAssignNode(NormalAssign, eachUse((VarDclNode*)counter, lexnode), (INode*)sum);
        inodeLexCopy((INode*)set, lexnode);
        *((INode**)nodep) = (INode*)set;
        inodeTypeCheckAny(pstate, (INode**)nodep);
        return 1;
    }

    node->methfld = (INode*)newMemberUseNode(step != NULL ? plusEqName : incrPostName);
    inodeLexCopy(node->methfld, (INode*)node);
    if (step != NULL) {
        node->args = newNodes(1);
        nodesAdd(&node->args, step);
    }
    else
        node->args = NULL;
    return 0;
}
