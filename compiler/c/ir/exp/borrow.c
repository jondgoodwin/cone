/** Handling for borrow expression nodes
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"

#include <assert.h>

// Create a borrowed ref node
// The type an injected borrow of 'node' points at, given as 'type', often a
// declaration: where the value's own type is a use of it naming invariant
// lifetimes, the use, so that the borrow keeps the brands the value carries
static INode *borrowPointee(INode *node, INode *type) {
    if (!lifeInvariantSeen || type == unknownType || !isExpNode(node))
        return type;
    INode *use = ((IExpNode*)node)->vtype;
    if (use != type && use != NULL && itypeGetTypeDcl(use) == itypeGetTypeDcl(type) && lifeTypeHasBrands(use))
        return use;
    return type;
}

INode *newBorrowMutRef(INode *node, INode* type, INode *perm) {
    type = borrowPointee(node, type);
    RefNode *reftype = type != unknownType ? newRefNodeFull(RefTag, node, borrowRef, perm, type) : (RefNode*)unknownType;
    RefNode *borrownode = newRefNodeFull(BorrowTag, node, borrowRef, perm, node);
    borrownode->vtype = (INode*)reftype;
    return (INode*)borrownode;
}

// Refuse a borrow of a place within a named constant's own value, reporting it
// once, where the whole constant array or string (borrowIsConstLit) was not
// what was borrowed. A constant is its literal wherever it is used (mod-globals.html#const,
// "Named constants"), so '&K' for 'const K = 5' is '&5', a temporary, and so is
// a borrow of a field or element of any constant. A place reached through a
// reference the constant holds is where that reference points, and is not
// refused here.
static int borrowRefusesConst(INode *place) {
    INode *node = place;
    while (node->tag == FldAccessTag || node->tag == ArrIndexTag) {
        INode *obj = ((FnCallNode*)node)->objfn;
        uint16_t objtag = iexpGetTypeDcl(obj)->tag;
        if (objtag == RefTag || objtag == ArrayRefTag || objtag == PtrTag || objtag == VirtRefTag)
            return 0;
        node = obj;
    }
    if (!nameUseNames(node, ConstDclTag))
        return 0;
    errorMsgNode(place, ErrorBadLval,
        "May not borrow from the named constant %s here. Each use of a constant is a fresh copy of its value, with no place in memory to point at; only a whole constant array or string is kept in one, and borrowed there.",
        &((ConstDclNode*)nameUseGetDcl((NameUseNode*)node))->namesym->namestr);
    return 1;
}

// A borrowed reference that may write ('&mut', '&uni') held in a place reached
// through a borrow that only reads ('car.owner' for a 'car &Car' holding
// 'owner &mut Person'), used where one that may write is wanted -- a receiver, an
// argument, an initializer -- is refused: through a '&' it is a '&', the
// permissions being the intersection of all gone through (mem-permissions.html#view,
// "Viewpoint Adaptation"). 'perm' is the permission the use asks for. Reports
// it and answers 1 when refused.
static int borrowHeldRefLendRefused(INode *held, INode *perm) {
    INode *heldtype = iexpGetTypeDcl(held);
    if ((heldtype->tag != RefTag && heldtype->tag != ArrayRefTag && heldtype->tag != VirtRefTag)
        || itypeGetTypeDcl(((RefNode*)heldtype)->region) != (INode*)borrowRef)
        return 0;
    INode *wanted = itypeGetTypeDcl(perm);
    if (wanted->tag != PermTag || !(permGetFlags(wanted) & MayWrite)
        || !(permGetFlags(((RefNode*)heldtype)->perm) & MayWrite) || permIsLock(((RefNode*)heldtype)->perm)
        || !iexpPathThroughBorrow(held) || iexpReachWrites(held))
        return 0;
    errorMsgNode(held, ErrorBadPerm,
        "Borrowed reference cannot obtain this permission: it is held in a place reached through a reference that only reads, and a `&` lends only `&` of the references it holds, `&mut` ones included. To change what it points at, reach it through a `&mut` (a method takes `self: &mut`).");
    return 1;
}

// An owning reference held in a place reached through a borrow that only reads
// ('h.app' for a 'h &Holder' holding 'app Uni[App]'), lent as a borrow that may
// write, is refused: a '&' lends only '&' of what it holds, owners included.
// So is one reached through a borrow that others share ('h &mut Holder'), lent
// as a '&uni' or a '&imm': a '&mut' lends only '&mut' (mem-borrowing.html#freezing, "What a borrow leaves its source free to do");
// the shared path may replace the owner and
// end what was lent. 'perm' is the permission the lend asks for. Reports it and
// answers 1 when refused.
int borrowOwnerLendRefused(INode *owner, INode *perm) {
    if (!isExpNode(owner) || !iexpIsLval(owner))
        return 0;
    if (borrowHeldRefLendRefused(owner, perm))
        return 1;
    INode *ownertype = iexpGetTypeDcl(owner);
    if ((ownertype->tag != RefTag && ownertype->tag != VirtRefTag)
        || itypeGetTypeDcl(((RefNode*)ownertype)->region) == (INode*)borrowRef)
        return 0;
    INode *wanted = itypeGetTypeDcl(perm);
    if (wanted->tag != PermTag || !iexpPathThroughBorrow(owner))
        return 0;
    int wantsWrite = permGetFlags(wanted) & MayWrite;
    // A '&imm' of an owner whose own value cannot change is no promise broken
    int wantsImm = wanted == (INode*)immPerm && (permGetFlags(((RefNode*)ownertype)->perm) & MayWrite);
    if (!wantsWrite && !wantsImm)
        return 0;
    INode *lvalperm = (INode*)uniPerm;
    uint16_t scope = 0;
    iexpGetLvalInfo(owner, &lvalperm, &scope);
    if (permIsLock(lvalperm))
        return 0;
    if (permGetFlags(lvalperm) & MayWrite) {
        // Writable, but is it the only path to the owner? '&uni' and '&imm' ask for that
        INode *held = itypeGetTypeDcl(lvalperm);
        if ((wanted != (INode*)uniPerm && !wantsImm) || held == (INode*)uniPerm || held == (INode*)newPerm)
            return 0;
        errorMsgNode(owner, ErrorBadPerm,
            "Cannot lend `&%s` of this owner: it is reached through a `%s` reference, which others share, and an owner reached that way lends at most `&mut`: another name can replace the owner while the loan is used.",
            wanted == (INode*)uniPerm ? "uni" : "imm", &inodeGetName(held)->namestr);
        return 1;
    }
    // A place that is 'imm' lends '&imm' of what it holds, owners included
    if (!wantsWrite && permMatches(wanted, lvalperm))
        return 0;
    errorMsgNode(owner, ErrorBadPerm,
        "Cannot lend `&%s` of this owner: it is reached through a reference that only reads, and a `&` lends only `&` of what it holds, owners included.",
        wanted == (INode*)uniPerm ? "uni" : wanted == (INode*)mutPerm ? "mut" : wanted == (INode*)immPerm ? "imm" : &inodeGetName(wanted)->namestr);
    return 1;
}

// Inject a typed, borrowed node on some node (expected to be an lval)
void borrowMutRef(INode **nodep, INode* type, INode *perm) {
    INode *node = *nodep;
    narrowBorrowed(node, perm, type);
    // Rather than borrow from a deref, just return the ptr node we are de-reffing.
    // Not through a lock-managed reference: only a borrow written out takes its
    // lock, so a method is not called on its value, nor an operator applied.
    if (node->tag == DerefTag) {
        StarNode *derefnode = (StarNode *)node;
        INode *reftype = iexpGetTypeDcl(derefnode->vtexp);
        if (reftype->tag == RefTag && permIsLock(((RefNode*)reftype)->perm))
            permLockRefused(node, ((RefNode*)reftype)->perm, "borrow implicitly");
        borrowOwnerLendRefused(derefnode->vtexp, perm);
        *nodep = derefnode->vtexp;
        return;
    }

    if (iexpIsLvalError(node) == 0) {
        errorMsgNode(node, ErrorInvType, "Auto-borrowing can only be done on an lval");
    }

    // Verify lval is mutable
    INode *lvalperm = (INode*)immPerm;
    uint16_t scope = 0;
    INode *lvalvar = iexpGetLvalInfo(node, &lvalperm, &scope);
    // A constant is refused as a temporary; only a mutable borrow of one is
    // refused below, as a borrow of something not mutable
    int refused = permMatches(perm, (INode*)immPerm) && borrowRefusesConst(node);
    if (!refused && permIsLock(lvalperm)) {
        permLockRefused(node, lvalperm, "borrow implicitly");
        refused = 1;
    }
    // A local lends 'uni' as a written '&uni' does (borrowTypeCheck), which a
    // method declaring 'self: &uni' is handed (fnCallBorrowReceiver)
    if (!refused && !permMatches(perm, lvalperm) && !borrowLocalLendsUni(node, lvalperm, scope, perm)) {
        // A '&uni' that cannot be lent says what the written '&uni' says
        if (itypeGetTypeDcl(perm) == (INode *)uniPerm)
            errorMsgNode((INode *)node, ErrorBadPerm, "Borrowed reference cannot obtain this permission");
        // A '&' method of a type declaring Immutable is lent 'imm' (fnCallBorrowReceiver),
        // which only a place nothing can change lends: not a 'var', nor a place reached
        // through 'mut'. Say so, rather than asking for a mutable borrow nothing asked for.
        else if (itypeGetTypeDcl(perm) == (INode *)immPerm && itypeIsImmutable(type))
            errorMsgNode((INode *)node, ErrorBadPerm, "Cannot borrow `imm` from this place: `%s` declares Immutable, so its `self: &` method is lent `imm`, and a `var` or a place held as `mut` can change, so it cannot lend that. Call it through a `let`, or give the method `self` by value",
                &inodeGetName(itypeGetTypeDcl(type))->namestr);
        else if (lvalvar && lvalvar->tag == VarDclTag && (lvalvar->flags & FlagEachVar))
            errorMsgNode((INode *)node, ErrorBadPerm, "Cannot borrow a mutable reference to `%s`, which is not mutable: the variable of an 'each' is a new one every pass that nothing can change. To change the items in place, walk src.mutItems()",
                &((VarDclNode *)lvalvar)->namesym->namestr);
        else if (lvalvar && lvalvar->tag == VarDclTag && (lvalvar->flags & FlagMacroBind))
            macroParmAssignRefused((INode *)node, (VarDclNode *)lvalvar);
        else if (lvalvar && lvalvar->tag == VarDclTag)
            errorMsgNode((INode *)node, ErrorBadPerm, "Cannot borrow a mutable reference to `%s`, which is not mutable",
                &((VarDclNode *)lvalvar)->namesym->namestr);
        else
            errorMsgNode((INode *)node, ErrorBadPerm, "Cannot borrow a mutable reference to a value that is not mutable");
    }

    // The lval's scope is the borrow's lifetime, as borrowTypeCheck records it
    // for a borrow written in source. This node is never type checked, so
    // nothing else would set it, and newRefNode's default means global.
    RefNode *reftype = (RefNode*)unknownType;
    if (type != unknownType) {
        reftype = newRefNodeFull(RefTag, node, borrowRef, perm, borrowPointee(node, type));
        reftype->scope = scope;
    }
    RefNode *borrownode = newRefNodeFull(BorrowTag, node, borrowRef, perm, node);
    borrownode->vtype = (INode*)reftype;
    *nodep = (INode*)borrownode;
}

void borrowTempRef(INode **nodep, INode *type, INode *perm, uint16_t scope) {
    INode *node = *nodep;
    RefNode *reftype = newRefNodeFull(RefTag, node, borrowRef, perm, type);
    reftype->scope = scope;
    RefNode *borrownode = newRefNodeFull(BorrowTag, node, borrowRef, perm, node);
    borrownode->vtype = (INode*)reftype;
    *nodep = (INode*)borrownode;
}

// Auto-inject a borrow note in front of 'from', to create totypedcl type
void borrowAuto(INode **from, INode *totypedcl) {
    // Borrow from array to create arrayref (only one supported currently)
    RefNode *arrreftype = (RefNode*)totypedcl;
    RefNode *addrtype = newRefNodeFull(ArrayRefTag, *from, borrowRef, newPermUseNode(roPerm), arrreftype->vtexp);
    // The slice lives as long as the array it borrows, as '&[]arr' written out
    // would; borrowAutoMatches has already established that 'from' is an lval
    INode *lvalperm = (INode*)immPerm;
    uint16_t scope = 0;
    iexpGetLvalInfo(*from, &lvalperm, &scope);
    addrtype->scope = scope;
    RefNode *borrownode = newRefNode(ArrayBorrowTag);
    inodeLexCopy((INode*)borrownode, *from);
    borrownode->vtype = (INode*)addrtype;
    borrownode->vtexp = *from;
    *from = (INode*)borrownode;
}

// Would borrowing as 'perm' from the '&uni' held in the place 'held' make a
// reference that others contradict? Where the place is reached through a
// reference that is not 'uni' ('*r' for an 'r & &uni List', or a '&mut &uni'),
// others may reach the same '&uni': a second '&uni' from it would not be unique,
// and a '&imm', which promises that nothing writes, would not hold either,
// unless that reference is '&imm' itself.
static int borrowUniHeldShared(INode *held, INode *perm) {
    INode *wanted = itypeGetTypeDcl(perm);
    if (wanted != (INode*)uniPerm && wanted != (INode*)immPerm)
        return 0;
    INode *link = iexpPathNonUniLink(held);
    return link != NULL
        && !(wanted == (INode*)immPerm && itypeGetTypeDcl(((RefNode*)link)->perm) == (INode*)immPerm);
}

// Is 'from' a '&uni' reference, slice or virtual reference held in a place that
// others reach, so that 'perm' ('uni' or 'imm') cannot be had from it?
int borrowUniSharedPlace(INode *from, INode *perm) {
    if (!isExpNode(from) || !iexpIsLval(from))
        return 0;
    INode *type = iexpGetTypeDcl(from);
    if (type->tag != RefTag && type->tag != ArrayRefTag && type->tag != VirtRefTag)
        return 0;
    RefNode *reftype = (RefNode*)type;
    return itypeGetTypeDcl(reftype->region) == (INode*)borrowRef
        && itypeGetTypeDcl(reftype->perm) == (INode*)uniPerm
        && borrowUniHeldShared(from, perm);
}

// Where no reborrow can stand in for such a '&uni' -- a conversion to another
// kind or type of reference, a pattern naming the permission, a method reached
// by dispatch -- asking 'perm' of it is refused here. Reports and answers 1.
int borrowUniSharedRefused(INode *from, INode *perm) {
    if (!borrowUniSharedPlace(from, perm))
        return 0;
    errorMsgNode(from, ErrorBadPerm,
        "Borrowed reference cannot obtain this permission: the `&uni` it comes from is held where others reach it, so it lends neither `&uni` nor `&imm`.");
    return 1;
}

// A '&uni' reference, slice or virtual reference held in a place reached through a
// borrow that only reads ('*r' for 'r' a '& &uni Shape'), where a conversion or a
// pattern asks for a permission that may write ('&mut' pattern): refused. A '&'
// lends only '&' of the references it holds (mem-permissions.html#view,
// "Viewpoint Adaptation"), the '&uni' included, so what the read-only path
// reaches must not be written through it. Narrower than borrowHeldRefLendRefused,
// which would also refuse a '&mut' held there. 'perm' is the permission asked.
// Reports it and answers 1 when refused.
int borrowUniReadPathRefused(INode *from, INode *perm) {
    if (!isExpNode(from) || !iexpIsLval(from))
        return 0;
    INode *type = iexpGetTypeDcl(from);
    if (type->tag != RefTag && type->tag != ArrayRefTag && type->tag != VirtRefTag)
        return 0;
    RefNode *reftype = (RefNode*)type;
    INode *wanted = itypeGetTypeDcl(perm);
    if (itypeGetTypeDcl(reftype->region) != (INode*)borrowRef
        || itypeGetTypeDcl(reftype->perm) != (INode*)uniPerm
        || wanted->tag != PermTag || !(permGetFlags(wanted) & MayWrite) || permIsLock(wanted)
        || !iexpPathThroughBorrow(from) || iexpReachWrites(from))
        return 0;
    errorMsgNode(from, ErrorBadPerm,
        "Borrowed reference cannot obtain this permission: the `&uni` it comes from is held in a place reached through a reference that only reads, and a `&` lends only `&` of the references it holds, `&uni` ones included. To change what it points at, reach it through a `&mut`.");
    return 1;
}

// Is 'from' a '&uni' reference (or '&uni' slice) held in a place, wanted as a
// borrowed reference of the same kind: '&', '&mut', '&imm' ... or another
// '&uni'? Handing it over borrows from it, a fresh and shorter loan, rather than
// handing over the reference itself: "a uni can be borrowed as mut or imm. After
// the borrowed references' last use, you once again have the original uni
// reference" (mem-permissions.html#recovery, "Getting a permission back"). That holds for a
// '&uni' wanted as a '&uni' too (mem-borrowing.html#handle, "Passing a borrow on"). An
// owning reference is not part of this: it is not a borrowed one.
// Where borrowUniHeldShared says the borrow may not be made, the answer is no:
// the '&uni' is then taken by value, a move out through a borrow, which flow
// refuses (ErrorMoveOut).
// Note: totypedcl has already done GetTypeDcl
int borrowUniReborrows(INode *from, INode *totypedcl) {
    RefNode *fromtype = (RefNode*)iexpGetTypeDcl(from);
    RefNode *totype = (RefNode*)totypedcl;
    return borrowUniReborrowsAcross(from, totypedcl) && totype->tag == fromtype->tag;
}

// The same, where the borrowed reference wanted is of another kind ('&uni Thing'
// made a virtual reference '&<imm Named', a '&uni' array made a slice
// '&imm Array[i32]') or of a supertype: the conversion's result still holds a
// borrow of what the '&uni' refers to, so it is borrowed from here too, not
// copied. Copied, it would be a second path to the referent with no loan tying
// it to the '&uni', and a write through the '&uni' would free or change what it
// points at (the lifetime invariant, references-and-regions.md, "Lifetimes: one invariant").
int borrowUniReborrowsAcross(INode *from, INode *totypedcl) {
    RefNode *fromtype = (RefNode*)iexpGetTypeDcl(from);
    RefNode *totype = (RefNode*)totypedcl;
    return (fromtype->tag == RefTag || fromtype->tag == ArrayRefTag || fromtype->tag == VirtRefTag)
        && fromtype->region == borrowRef
        && itypeGetTypeDcl(fromtype->perm) == (INode*)uniPerm
        && (totype->tag == RefTag || totype->tag == ArrayRefTag || totype->tag == VirtRefTag)
        && totype->region == borrowRef
        && iexpIsLval(from)
        && !borrowUniHeldShared(from, totype->perm);
}

// Rewrite the reference 'from' to the borrow '&perm *from', typed as a borrowed
// reference to 'vtexp', as borrowTypeCheck would build it if written out: the
// lifetime of a borrow of '*from' (iexpGetLvalInfo). The permission has already
// been checked by the match that asked for it. A slice is borrowed from by a
// borrow of its de-reference, which generation hands on as the slice itself.
static void borrowDerefOf(INode **from, INode *perm, INode *vtexp) {
    RefNode *fromtype = (RefNode*)iexpGetTypeDcl(*from);
    int slice = fromtype->tag == ArrayRefTag;
    int virt = fromtype->tag == VirtRefTag;
    StarNode *deref = newStarNode(DerefTag);
    inodeLexCopy((INode*)deref, *from);
    deref->vtexp = *from;
    deref->vtype = slice ? (INode*)newArrayDerefNodeFrom(fromtype) : fromtype->vtexp;

    INode *lvalperm = (INode*)immPerm;
    uint16_t scope = 0;
    iexpGetLvalInfo((INode*)deref, &lvalperm, &scope);

    if (!slice && !virt)
        narrowBorrowed((INode*)deref, perm, vtexp);
    RefNode *reftype = newRefNodeFull(slice ? ArrayRefTag : virt ? VirtRefTag : RefTag, *from, borrowRef, perm, vtexp);
    reftype->scope = scope;
    // A virtual reference keeps its markers ('+ ShapeKeeping') through a reborrow
    if (virt)
        reftype->marks = fromtype->marks;
    RefNode *borrownode = newRefNodeFull(slice ? ArrayBorrowTag : BorrowTag, *from, borrowRef, perm, (INode*)deref);
    borrownode->vtype = (INode*)reftype;
    *from = (INode*)borrownode;
}

// Borrow from a '&uni' reference as the borrowed reference 'totypedcl' wants, by
// rewriting it to the reborrow '&mut *from' (or '&uni *from') that
// borrowTypeCheck would build if written out: the same permission check, and the
// lifetime of the variable the reference is held in. Flow analysis then sees a
// borrow of '*from', which freezes the reference while the borrow is used, and
// not a move of it.
void borrowUniReborrow(INode **from, INode *totypedcl) {
    RefNode *totype = (RefNode*)totypedcl;
    borrowDerefOf(from, totype->perm, totype->vtexp);
}

void borrowUniReborrowAcross(INode **from, INode *totypedcl) {
    RefNode *fromtype = (RefNode*)iexpGetTypeDcl(*from);
    borrowDerefOf(from, ((RefNode*)totypedcl)->perm, fromtype->vtexp);
}

// A variable the compiler makes to hold what a 'match' or the like looks at
// ('match *m') asks for no permission of its own, so where the value is a '&uni'
// that may not be borrowed from as one (borrowUniHeldShared), borrow from it with
// what the path allows: '&mut' where every reference on the way writes, else '&'.
// What the holder is then asked to do is checked against that.
void borrowUniHeldLook(INode **from) {
    INode *type = iexpGetTypeDcl(*from);
    if (type->tag != RefTag && type->tag != ArrayRefTag && type->tag != VirtRefTag)
        return;
    RefNode *fromtype = (RefNode*)type;
    if (fromtype->region != borrowRef || itypeGetTypeDcl(fromtype->perm) != (INode*)uniPerm
        || !iexpIsLval(*from) || !borrowUniHeldShared(*from, fromtype->perm))
        return;
    borrowDerefOf(from, newPermUseNode(iexpReachWrites(*from) ? mutPerm : roPerm), fromtype->vtexp);
}

// 'x += y' where 'x' is a reference that moves, a sole owner or a '&uni' borrow:
// the compound's rewrite takes its receiver into a temporary, which would move it
// out of 'x'. The place it changes is what the reference refers to, as in
// '*x = *x + y', so rewrite 'x' to the borrow '&mut *x', checked as one written
// out is. A reference that copies, one that only reads, a lock, or a value not
// held in a place is left as it is
void borrowOpAssgnReferent(INode **from) {
    if (iexpGetTypeDcl(*from)->tag != RefTag)
        return;
    RefNode *fromtype = (RefNode*)iexpGetTypeDcl(*from);
    if (!itypeIsMove((INode*)fromtype) || permIsLock(fromtype->perm)
        || !(permGetFlags(fromtype->perm) & MayWrite) || !iexpIsLval(*from))
        return;
    borrowOwnerLendRefused(*from, (INode*)mutPerm);   // reports; the borrow is made either way
    borrowDerefOf(from, newPermUseNode(mutPerm), fromtype->vtexp);
}

// Is 'from' an owning reference that is the only holder of its value (a 'Uni',
// a 'Rc' still 'uni'), held in a place, wanted as a borrowed reference that
// may not be shared ('&uni')? An owning reference coerced to a borrowed one is
// borrowed from, whatever the borrow's permission: the owner stays, frozen
// while the borrow is used, and still ends its value at its own scope's end
// (mem-borrowing.html#handle, "Passing a borrow on"; mem-permissions.html#fromuni, "From uni, for a while").
// A coercion to '&' or '&mut' is a recast that flow analysis already
// sees as that borrow (pwOwnedLent); one to a '&uni' is a move type, which would
// move the owner into a reference that ends nothing. Note: totypedcl has
// already done GetTypeDcl
int borrowOwnerLendsUni(INode *from, INode *totypedcl) {
    RefNode *fromtype = (RefNode*)iexpGetTypeDcl(from);
    RefNode *totype = (RefNode*)totypedcl;
    return (fromtype->tag == RefTag || fromtype->tag == VirtRefTag)
        && itypeGetTypeDcl(fromtype->region) != borrowRef
        && itypeIsMove((INode*)fromtype)
        && totype->tag == fromtype->tag && totype->region == borrowRef && itypeIsMove(totypedcl)
        && iexpIsLval(from);
}

// Lend such an owning reference by rewriting it to the borrow '&uni *from',
// typed as a borrow of what the owner points at. The caller then coerces that
// borrow to the type wanted, which may still be a recast (an enrichment's base).
void borrowOwnerLend(INode **from, INode *totypedcl) {
    RefNode *totype = (RefNode*)totypedcl;
    borrowDerefOf(from, totype->perm, ((RefNode*)iexpGetTypeDcl(*from))->vtexp);
}

// Can we safely auto-borrow to match expected type?
// Note: totype has already done GetTypeDcl
int borrowAutoMatches(INode *from, RefNode *totype) {
    // We can only borrow from an lval
    if (!iexpIsLval(from))
        return 0;
    INode *fromtype = iexpGetTypeDcl(from);

    // Handle auto borrow of array to obtain a borrowed array reference (slice)
    if (totype->tag == ArrayRefTag && fromtype->tag == ArrayTag) {
        return (itypeIsSame(((RefNode*)totype)->vtexp, arrayElemType(fromtype))
            && itypeGetTypeDcl(totype->perm) == (INode*)roPerm && itypeGetTypeDcl(totype->region) == borrowRef);
    }
    return 0;
}

// Serialize borrow node
void borrowPrint(RefNode *node) {
    inodeFprint("&(");
    inodePrintNode(node->vtype);
    inodeFprint("->");
    inodePrintNode(node->vtexp);
    inodeFprint(")");
}

// Answer whether '&[]value' means the value type's own whole-value '&[]' method
// rather than a slice over the value itself.
//
// A type may give '&[]' its own meaning, and the indexed form already honors it:
// '&mut v[i]' parses to a FlagIndex|FlagBorrow call, which fnCallTypeCheck names
// '&[]' and dispatches like any other method. The whole-value form parses to this
// borrow node instead and never becomes a call, so it never reached dispatch.
//
// The probe alters nothing and reports nothing. A type declaring no such method,
// or none whose 'self' accepts the receiver this borrow would make, keeps the
// borrow's own meaning -- over a non-array that is a one-element slice, which is
// deliberate.
static int borrowRefIndexDispatches(RefNode *node) {
    INode *lvaltype = iexpGetTypeDcl(node->vtexp);
    if (!isMethodType(lvaltype))
        return 0;
    INode *found = aliasDclResolve(iNsTypeFindFnField((INsTypeNode*)lvaltype, refIndexName));
    if (found == NULL || !(found->flags & FlagMethFld)
        || (found->tag != FnDclTag && found->tag != FnOverloadDclTag))
        return 0;

    // Probe with the receiver the borrow is about to become, which is the
    // permission the borrow's own inference below would settle on.
    INode *perm = node->perm != unknownType ? node->perm
        : newPermUseNode(itypeIsConcrete(lvaltype) || itypeHeldUnsizedEnum(lvaltype) ? roPerm : opaqPerm);
    INode *recvr = newBorrowMutRef(node->vtexp, lvaltype, perm);
    enum OverloadMatch status;
    return iNsTypeFindMethod(found, &recvr, NULL, &status) != NULL;
}

// Answer whether '&v[i]' should be re-associated to '(&v)[i]'.
//
// A borrow reaches the whole suffixed term, so the parser hands '&v[i]' over as a
// borrow of the indexed element. That is the meaning, but it is not the shape the
// index wants: a type may declare its own '`&[]`', and that method decides what a
// reference to one of its elements is -- taking the very receiver this borrow
// would make. Reading past it to the by-value '`[]`' would borrow a temporary.
//
// So the index takes the borrow as its receiver and becomes the whole expression,
// which is also the shape fnCallArrIndex has always wanted for an array, a slice
// or a pointer. Only an index directly on the term qualifies: '&x[i].a' borrows
// the field, and its index is a plain one.
//
// A type in that position is not a receiver and is left alone. '&Box[i64]' is an
// instantiation and never arrives here at all, refNameRes having kept the whole
// node a type. A literal in brackets, '&Point[1, 2]' (a struct's, refused;
// a variant's is a call, '&Some(x)'), does arrive, and stays a literal rather than becoming an
// index of '&Point' -- a temporary, which the borrow refuses below. It used to
// be a literal of the reference type, which nothing accepted.
// Nor is a list of type arguments an index: '&half[i64]' and
// '&Holder.pick[i32]' borrow the instance they name, which re-associating would
// strip of its type arguments, leaving a type to index '&half' by.
static int borrowReassocIndex(RefNode *node) {
    if (node->tag != BorrowTag || node->vtexp->tag != FnCallTag)
        return 0;
    FnCallNode *index = (FnCallNode*)node->vtexp;
    return (index->flags & FlagIndex) && index->methfld == NULL && !isTypeNode(index->objfn)
        && !fnCallHasTypeArgs(index);
}

// Answer whether a borrow's operand is a literal constant with storage of its
// own: a string literal, or an array literal whose elements are all constants
// ('&[1, 2, 3]'). Generation places either in a constant global, so it is
// borrowed as a global constant is: for as long as the program runs, and
// immutably. An array literal with a computed element has no such place. A
// named constant is its literal wherever it is used (mod-globals.html#const, "Named
// constants"), so '&K' is borrowed as its literal would be.
int borrowIsConstLit(INode *node) {
    while (nameUseNames(node, ConstDclTag))
        node = ((ConstDclNode*)nameUseGetDcl((NameUseNode*)node))->value;
    return node->tag == StringLitTag
        || (node->tag == ArrayLitTag && arrayLitIsLiteral((ArrayNode*)node));
}

// Is this a reference type whose referent is not the reference's own: a
// borrowed reference, or a pointer?
static int borrowRefersAway(INode *typedcl) {
    if (typedcl->tag == PtrTag)
        return 1;
    return (typedcl->tag == RefTag || typedcl->tag == ArrayRefTag || typedcl->tag == VirtRefTag)
        && itypeGetTypeDcl(((RefNode*)typedcl)->region) == borrowRef;
}

INode **borrowTempRoot(INode **nodep) {
    while (1) {
        INode *node = *nodep;
        if (isNameUseNode(node) || borrowIsConstLit(node))
            return NULL;
        switch (node->tag) {
        case FldAccessTag:
        case ArrIndexTag:
            nodep = &((FnCallNode*)node)->objfn;
            if (borrowRefersAway(iexpGetTypeDcl(*nodep)))
                return NULL;
            break;
        case DerefTag:
            nodep = &((StarNode*)node)->vtexp;
            if (borrowRefersAway(iexpGetTypeDcl(*nodep)))
                return NULL;
            break;
        case CastTag:
            if (node->flags & FlagConvert)
                return nodep;
            nodep = &((CastNode*)node)->exp;
            break;
        default:
            return nodep;
        }
    }
}

// Retype a borrowed constant array literal to the reference type it is wanted
// as, when their element types differ: '&[1, 2, 3]' wanted as a '&Array[u32]'. The
// literal was typed from its elements alone, since a borrow passes no expected
// type to what it borrows, so its untyped number literals settled on i32. Coercing
// each element to the wanted element type is what arrayLitCoerce does for the
// literal unborrowed. Return 0, having changed nothing, where the borrow is not
// of a constant array literal or the wanted type is not a reference to an
// array or a slice; arrayLitCoerce returns 0 where an element does not coerce.
int borrowConstLitCoerce(INode *from, INode *totypedcl) {
    if ((from->tag != BorrowTag && from->tag != ArrayBorrowTag)
        || (totypedcl->tag != RefTag && totypedcl->tag != ArrayRefTag))
        return 0;
    RefNode *borrow = (RefNode*)from;
    INode *lit = borrow->vtexp;
    RefNode *fromtype = (RefNode*)borrow->vtype;
    if (lit->tag != ArrayLitTag || !arrayLitIsLiteral((ArrayNode*)lit)
        || fromtype->tag != (from->tag == BorrowTag ? RefTag : ArrayRefTag))
        return 0;
    INode *littype = ((IExpNode*)lit)->vtype;
    if (littype->tag != ArrayTag)
        return 0;

    // The array type wanted: a reference's own, or one of the literal's count
    // holding the slice's element type
    INode *wanted;
    if (totypedcl->tag == RefTag)
        wanted = itypeGetTypeDcl(((RefNode*)totypedcl)->vtexp);
    else
        wanted = (INode*)newArrayNodeTyped(lit, (size_t)arrayDim1(littype), ((RefNode*)totypedcl)->vtexp);
    if (wanted->tag != ArrayTag || !arrayLitCoerce((ArrayNode*)lit, wanted))
        return 0;

    // The borrow's type is rebuilt around the retyped literal, keeping its
    // permission and its lifetime, as borrowTypeCheck built it
    littype = ((IExpNode*)lit)->vtype;
    RefNode *reftype = newRefNodeFull(fromtype->tag, from, borrowRef, fromtype->perm,
        from->tag == BorrowTag ? littype : arrayElemType(littype));
    reftype->scope = fromtype->scope;
    borrow->vtype = (INode*)reftype;
    return 1;
}

// A borrow of a place reached through a lock-managed reference, 'Arc[Mutex,
// T]': '&mut *p', '&*p', '&mut p.x', '&mut p[i]'. The reference itself reaches
// nothing (permGetFlags), so the borrow reads through a guard instead: 'p'
// becomes a conversion (FlagLockAcquire) to a reference of the same region
// and value, whose permission says which lock it holds (permHeld) -- the
// mutable one for a borrow that may write ('&mut', '&uni', '&mut1'), the read
// one otherwise, where the lock has one. Generation takes the lock as it makes
// the guard (genlLockAcquire); the guard is a new owner of the value, a copy
// of 'p' (flow counts it, or moves a temporary 'p' in), so the value outlives
// it whatever becomes of 'p'. It is a temporary, so it dies, giving the lock
// back before its owner goes (genlRegionDealiasPart), at the end of the
// statement, or of the block where a local's initializer extends it, on
// every path out; there the lock goes back earlier, at the borrow's last use
// (flowpath.c, pwLockPoint). The borrow is a borrow of the guard, which the
// lifetime checks and the loan walk keep from being used after it dies. Only the
// reference nearest the borrow is locked: a place reached through another
// lock-managed reference before it is a read through that one, refused.
// Answer whether the borrow is now through a guard.
static int borrowLockPlace(TypeCheckState *pstate, RefNode *node) {
    INode **placep = &node->vtexp;
    // The inner link of an index chain, '&mut p[i]', borrows the reference's
    // value, as the dereference injected below for any other reference would
    INode *exptype = iexpGetTypeDcl(*placep);
    if ((node->flags & FlagSuffix) && exptype->tag == RefTag && permIsLock(((RefNode*)exptype)->perm)) {
        StarNode *deref = newStarNode(DerefTag);
        inodeLexCopy((INode*)deref, *placep);
        deref->vtexp = *placep;
        deref->vtype = ((RefNode*)exptype)->vtexp;
        *placep = (INode*)deref;
    }
    while (1) {
        INode *place = *placep;
        INode **refp;
        switch (place->tag) {
        case DerefTag:
            refp = &((StarNode*)place)->vtexp;
            break;
        case FldAccessTag:
        case ArrIndexTag:
            refp = &((FnCallNode*)place)->objfn;
            break;
        default:
            return 0;
        }
        RefNode *reftype = (RefNode*)iexpGetTypeDcl(*refp);
        if (reftype->tag == RefTag && permIsLock(reftype->perm)) {
            StructNode *lock = permLockOf(reftype->perm);
            int kind = node->perm != unknownType && isTypeNode(node->perm)
                && (permGetFlags(node->perm) & MayWrite) ? LockHeldMut : LockHeldRead;
            RefNode *guardtype = newRefNodeFull(RefTag, *refp, reftype->region,
                newPermUseNode(permHeld(lock, kind)), reftype->vtexp);
            inodeTypeCheckAny(pstate, (INode**)&guardtype);
            CastNode *guard = newConvCastNode(*refp, (INode*)guardtype);
            inodeLexCopy((INode*)guard, *refp);
            guard->flags |= FlagLockAcquire;
            *refp = (INode*)guard;
            return 1;
        }
        // A place reached through any other reference, or a pointer, is
        // wherever that points
        if (reftype->tag == RefTag || reftype->tag == ArrayRefTag || reftype->tag == VirtRefTag
            || reftype->tag == PtrTag)
            return 0;
        placep = refp;
    }
}

uint16_t borrowTempScope(TypeCheckState *pstate) {
    // A global's value is type checked at scope 0, but one that is not a
    // constant is run by a function (a setup, modAddSetup), whose temporaries
    // die with its block: the main block's scope, as in 'init'
    return (uint16_t)(pstate->scope == 0 ? 2 : pstate->scope);
}

// A 'var' local variable, or a part of one held by value, lends '&uni': a source
// reached as 'uni' is what a local variable is (mem-permissions.html#fromuni, "From uni, for a while"). The
// stack alone owns it, so nothing else can name it, and the loan walk freezes it
// against reading and changing until the borrow's last use (mem-borrowing.html#freezing,
// "What a borrow leaves its source free to do"). Nothing is reached through a
// reference that is not 'uni' on the way (iexpPathNonUniLink), and the variable
// is not a global, which others may name. A 'let' local promises no change and
// lends no '&uni'. 'lvalperm' is what the place grants (a local's own 'var');
// 'refperm' the permission asked.
int borrowLocalLendsUni(INode *lval, INode *lvalperm, uint16_t scope, INode *refperm) {
    if (itypeGetTypeDcl(refperm) != (INode *)uniPerm || itypeGetTypeDcl(lvalperm) != (INode *)mutPerm || scope == 0)
        return 0;
    INode *root = lval;
    while (root->tag == FldAccessTag || root->tag == ArrIndexTag)
        root = ((FnCallNode *)root)->objfn;
    if (!nameUseNames(root, VarDclTag) || iexpPathNonUniLink(lval))
        return 0;
    return 1;
}

// The receiver borrow of an '&imm x[i]' that calls '[]' (fnCallTypeCheck sets it): refused with the reason
RefNode *borrowImmIndexRecv = NULL;

// Type check a borrow. 'lent' is one the compiler made of a call's argument
// (borrowLendArg), whose operand is already checked: the steps that read its
// written shape, and the check itself, are done
static void borrowCheck(TypeCheckState *pstate, RefNode **nodep, int lent) {
    RefNode *node = *nodep;

    // '&uni ps[i]' over a row of a type declaring SoaLayout: the row is split into columns
    if (!lent && !(node->flags & FlagSuffix) && fnCallSoaRowBorrow(node->vtexp)) {
        *((INode**)nodep) = newErrorNode((INode*)node);
        return;
    }
    // '&uni ps[i].f' is '&uni ps.f[i]': the field of the row, lowered to the column's element
    // before the borrow of an index is reassociated below
    if (!lent && !(node->flags & FlagSuffix) && fnCallSoaFieldLower(&node->vtexp) < 0) {
        *((INode**)nodep) = newErrorNode((INode*)node);
        return;
    }

    if (!lent && borrowReassocIndex(node)) {
        FnCallNode *index = (FnCallNode*)node->vtexp;
        node->vtexp = index->objfn;
        node->flags |= FlagSuffix;  // the borrow is now the inner link of an index chain
        index->objfn = (INode*)node;
        index->flags |= FlagBorrow;
        *((INode**)nodep) = (INode*)index;
        inodeTypeCheckAny(pstate, (INode**)nodep);
        return;
    }

    // '&mut u.fields[i].adv': a borrow that may write reaches the indexes in its
    // place through their '&[]', the elements' mutable borrows, as an assignment
    // to the place does (fnCallSetPlace). A place that is itself an index is
    // borrowed by its '&[]' (borrowReassocIndex), unless it is the receiver of
    // the index this borrow is the inner link of.
    INode *writes = NULL;
    if (node->perm != unknownType && isTypeNode(node->perm) && (permGetFlags(node->perm) & MayWrite)) {
        writes = node->vtexp;
        if (!(node->flags & FlagSuffix) && writes->tag == FnCallTag && (writes->flags & FlagIndex)
            && ((FnCallNode*)writes)->methfld == NULL)
            writes = ((FnCallNode*)writes)->objfn;
    }
    uint32_t setmark = writes ? fnCallSetPlace(writes) : 0;
    // '&*s' over a slice reference borrows what it points at, as a slice again
    if (node->tag == BorrowTag && node->vtexp->tag == DerefTag && !(node->flags & FlagSuffix))
        derefSliceBorrowed = (StarNode*)node->vtexp;
    // A literal borrowed is taken as its bytes before it is checked, so that the bytes of a
    // '#embed' file are not asked to be text (slitTypeCheck leaves an array as it is)
    if (!lent && node->vtexp->tag == StringLitTag)
        slitAsArray((SLitNode*)node->vtexp);
    int placed = lent || iexpTypeCheckAny(pstate, &node->vtexp);
    derefSliceBorrowed = NULL;
    if (placed && node->tag == BorrowTag && node->vtexp->tag == DerefTag && !(node->flags & FlagSuffix)
        && ((IExpNode*)node->vtexp)->vtype->tag == ArrayDerefTag)
        node->tag = ArrayBorrowTag;
    if (writes)
        fnCallSetPlaceEnd(setmark);
    if (placed == 0)
        return;

    // A borrow needs a value to point at: a call that returns nothing (or never
    // returns, 'panic') gives none, and no temporary of no type can be made for it.
    // A place of no type is not this: a field of a generic 'R' instanced with void
    // is borrowed (thread's Packet), so only a call is refused
    if (node->vtexp->tag == FnCallTag && iexpGetTypeDcl(node->vtexp)->tag == VoidTag) {
        errorMsgNode(node->vtexp, ErrorNotTyped,
            "Expected a typed expression: a borrow needs a value, and this gives none.");
        *((INode**)nodep) = newErrorNode((INode*)node);
        return;
    }

    // A written borrow of a string literal, '&"text"', borrows the bytes the
    // text is kept in: a reference to an array of its length, '&[]"text"' the
    // slice of them. (The literal alone is the borrow of its text, '&imm str'.)
    if (!lent && node->vtexp->tag == StringLitTag)
        slitAsArray((SLitNode*)node->vtexp);

    // A borrow reaches the whole suffixed term, so '&p.sum()' borrows the
    // call's result -- a temporary -- and '(&p).sum()' is how a method is
    // called on a borrowed receiver. A constant literal is not a temporary: it
    // has a place in a constant global. An array literal's elements computed
    // from constants alone are constants too, folded here into the literals
    // they compute (litFoldConst), so '&[R | G, B]' is one.
    if (node->vtexp->tag == ArrayLitTag)
        litFoldConst(&node->vtexp);
    // A borrow through a lock-managed reference reads through the guard that
    // takes its lock, a temporary, which the rule below extends like any other
    borrowLockPlace(pstate, node);
    // A place rooted in a temporary, borrowed in a local's initializer, may be
    // one Rust's rule extends to the end of the block: the temporary becomes a
    // hidden local of the block, kept if the borrow turns out to extend it
    // (vardcl.c, "Temporaries an initializer extends"). Any other is borrowed
    // where it is, and lives to the end of its statement, as Rust's does: flow
    // keeps it in a slot (flowTempBorrowed), and the loan walk refuses a borrow
    // of it used after that.
    INode **temp = borrowTempRoot(&node->vtexp);
    if (temp)
        varDclExtendTemp(pstate, temp);

    // An inline function has no code of its own: generation copies its body
    // into each caller and emits no symbol, so a reference to it would point at
    // nothing. An anonymous 'inline' function arrives the same way, as a name
    // use of the lifted declaration. The reference type is still built below,
    // so the rest of the function type checks without follow-on noise. Nor has
    // an intrinsic: the compiler expands its meaning, or its fallback body, at
    // each call.
    if (nameUseNames(node->vtexp, FnDclTag)
        && (((FnDclNode*)nameUseGetDcl((NameUseNode*)node->vtexp))->dclinfo.facts & DclIntrinsic)) {
        errorMsgNode(node->vtexp, ErrorInlineRef,
            "May not borrow a reference to an intrinsic. The compiler expands what it does at each call, so it has no code of its own to point at.");
    }
    else if (nameUseNames(node->vtexp, FnDclTag)
        && (nameUseGetDcl((NameUseNode*)node->vtexp)->flags & FlagInline)) {
        errorMsgNode(node->vtexp, ErrorInlineRef,
            "May not borrow a reference to an inline function. Its body is copied into each caller, so it has no code of its own to point at.");
    }
    // A GPU has no pointers to code: every call is inlined into the kernel
    else if (flowGpu && nameUseNames(node->vtexp, FnDclTag)) {
        errorMsgNode(node->vtexp, ErrorGpuUnavailable,
            "In GPU code a function cannot be borrowed as a reference to it, '&%s': a GPU has no pointers to code. Call it, or give it to a function generic over its signature, '[F: fn(...)]', which is inlined.",
            &((NameUseNode*)node->vtexp)->namesym->namestr);
    }

    // Where '&[]value' dispatches to the value's own '&[]' method, the receiver
    // that method wants is a plain borrow of the value. Retag to build exactly
    // that, so the lval, permission and lifetime checks below are the ones a
    // hand-written '&mut value' gets, and wrap the result in the call afterward.
    // A borrow carrying suffixes is a link in a chain -- '&[]mut v.field' borrows
    // the field -- and is not the whole-value form.
    int dispatchRefIndex = node->tag == ArrayBorrowTag && !(node->flags & FlagSuffix)
        && borrowRefIndexDispatches(node);
    if (dispatchRefIndex)
        node->tag = BorrowTag;

    // Auto-deref the exp, if we are borrowing a reference to a reference's field or indexed value
    INode *exptype = iexpGetTypeDcl(node->vtexp);
    if ((node->flags & FlagSuffix) && (exptype->tag == RefTag || exptype->tag == PtrTag || exptype->tag == ArrayRefTag)) {
        StarNode *deref = newStarNode(DerefTag);
        deref->vtexp = node->vtexp;
        if (exptype->tag == ArrayRefTag)
            deref->vtype = (INode*)newArrayDerefNodeFrom((RefNode*)exptype);
        else
            deref->vtype = ((RefNode*)exptype)->vtexp;  // assumes StarNode has field in same place
        node->vtexp = (INode*)deref;
    }

    // Setup lval, perm and scope info as if we were borrowing from a global constant literal.
    // If not, extract this info from expression nodes
    uint16_t scope = 0;  // global
    INode *lval = node->vtexp;
    INode *lvalperm = (INode*)immPerm;
    scope = 0;  // Global
    int refused = 0;
    INode *lvalvar = NULL;
    if (!borrowIsConstLit(lval)) {
        // lval is the variable or variable sub-structure we want to get a reference to
        // From it, obtain variable we are borrowing from and actual/calculated permission
        // A place reached through a reference held in no variable -- the one
        // a call returned, '&id(&x).n' or '&*id(&x)' -- has no variable at its
        // root, but is still a place: it is where that reference points, and
        // lives as long as the reference's type says (iexpScopeThroughRef), as
        // a place reached through a reference held in a variable does. A place
        // rooted in a temporary itself is reached through nothing but this
        // borrow ('uni', unless an owner or a field on the way says less), and
        // lives no longer than the block it is made in (borrowTempScope).
        lvalperm = (INode*)uniPerm;
        lvalvar = iexpGetLvalInfo(lval, &lvalperm, &scope);
        // So is a lock's guard (borrowLockPlace) where no declaration
        // extended it: it dies at the statement's end, giving the lock back,
        // and the loan walk refuses the borrow used after that
        if (lvalvar == NULL && borrowTempRoot(&node->vtexp) != NULL)
            scope = borrowTempScope(pstate);
        // Refused once; the reference is still typed, so its uses check quietly
        refused = borrowRefusesConst(lval);
    }
    INode *lvaltype = ((IExpNode*)lval)->vtype;

    // The reference's value type is currently unknown
    // Let's infer this value type from the lval we are borrowing from
    uint16_t tag;
    INode *refvtype;
    RefNode *vreborrow = NULL;  // '&perm *v' of a virtual reference: a borrowed one over the same pair
    if (node->tag == BorrowTag && !(node->flags & FlagSuffix) && node->vtexp->tag == DerefTag) {
        INode *vt = iexpGetTypeDcl(((StarNode*)node->vtexp)->vtexp);
        if (vt->tag == VirtRefTag)
            vreborrow = (RefNode*)vt;
    }
    if (vreborrow) {
        tag = VirtRefTag;
        refvtype = lvaltype;
    }
    else if (node->tag == BorrowTag) {
        tag = RefTag;
        refvtype = lvaltype;
    }
    else {
        tag = ArrayRefTag;  // Borrowing to create an array reference
        if (lvaltype->tag == ArrayTag) {
            refvtype = arrayElemType(lvaltype);
        }
        else if (lvaltype->tag == ArrayDerefTag) {
            refvtype = ((RefNode*)lvaltype)->vtexp;
        }
        else
            refvtype = lvaltype;  // a one-element slice!
    }

    // Ensure requested/inferred permission matches lval's permission
    INode *refperm = node->perm;
    if (refperm == unknownType) {
        // a virtual reference's trait is not concrete, but '&<Trait' is the read-only one
        // An '@unsized' enum has no single size but is read as any struct is: its
        // tag says which variant it is, as '&Node' written has 'ro'
        refperm = newPermUseNode(vreborrow || itypeIsConcrete(refvtype) || itypeLenBodyElem(refvtype)
            || itypeHeldUnsizedEnum(refvtype) ? roPerm : opaqPerm);
        // Immutable's rule one: 'imm', where the place allows it. A place that
        // does not (a 'var' variable, a 'ro' borrow) keeps the ordinary default,
        // so that a borrow of what is already held stays possible
        INode *immperm = tag == RefTag ? refImmutableDefaultPerm(refvtype) : NULL;
        if (immperm && permMatches(immperm, lvalperm) != NoMatch)
            refperm = immperm;
    }
    // Rule two, for a permission written
    else if (tag == RefTag && refImmutableBan((INode*)node, refperm, refvtype)) {
        refused = 1;
        refperm = newPermUseNode(immPerm);
    }
    if (!refused && !permMatches(refperm, lvalperm) && !borrowLocalLendsUni(lval, lvalperm, scope, refperm)) {
        if (lvalvar && lvalvar->tag == VarDclTag && (lvalvar->flags & FlagMacroBind))
            macroParmAssignRefused((INode *)node, (VarDclNode *)lvalvar);
        else if (node == borrowImmIndexRecv)
            errorMsgNode((INode *)node, ErrorBadPerm,
                "`&imm x[i]` calls `[]`, which is accepted only where the collection itself is reached as `imm`, and this one is not. "
                "Make it a `let`, take it as `&imm`, or write `&x[i]` for a read-only borrow of the element");
        else
            errorMsgNode((INode *)node, ErrorBadPerm, "Borrowed reference cannot obtain this permission");
    }

    RefNode *reftype = newRefNodeFull(tag, (INode*)node, borrowRef, refperm, refvtype);
    reftype->scope = scope;
    if (vreborrow)
        reftype->marks = vreborrow->marks;
    node->vtype = (INode *)reftype;
    if (tag == RefTag && !refused)
        narrowBorrowed(lval, refperm, refvtype);

    // The borrowed receiver is now typed, so the method call can be selected
    // against it, exactly as '(&mut value).`&[]`()' is.
    if (dispatchRefIndex) {
        FnCallNode *call = newFnCallOpnameLower((INode*)node, (INode*)node, refIndexName, 0);
        fnCallLowerMethod(pstate, call);
        *nodep = (RefNode*)call;
    }
}

// Analyze borrow node
void borrowTypeCheck(TypeCheckState *pstate, RefNode **nodep) {
    borrowCheck(pstate, nodep, 0);
}

// Lending takes a parameter written '&T': a borrow that only reads, so never
// '&mut', '&uni', '&opaq' or a written '&imm' (the 'imm' an Immutable type's
// plain '&' is does count), and neither a slice, a virtual reference nor a
// reference to a function. The argument is of exactly T: nothing is converted,
// widened or wrapped, but an untyped number literal takes T as it does where T
// is wanted by value. A string literal is left to slitBorrowCoerce.
int borrowLendMatches(INode *arg, INode *parmtype) {
    if (!isExpNode(arg) || arg->tag == StringLitTag)
        return 0;
    INode *parmdcl = itypeGetTypeDcl(parmtype);
    if (parmdcl->tag != RefTag)
        return 0;
    RefNode *ref = (RefNode*)parmdcl;
    if (itypeGetTypeDcl(ref->region) != borrowRef || !isTypeNode(ref->perm))
        return 0;
    INode *perm = itypeGetTypeDcl(ref->perm);
    if (perm != (INode*)roPerm && !(perm == (INode*)immPerm && ref->permImmDefault))
        return 0;
    INode *held = itypeGetTypeDcl(ref->vtexp);
    if (held->tag == FnSigTag || held->tag == VoidTag)
        return 0;
    if (litIsUntypedNumber(arg))
        return (held->tag == UintNbrTag || held->tag == IntNbrTag || held->tag == FloatNbrTag)
            && iexpMatches(&arg, held, Coercion) != NoMatch;
    INode *argtype = ((IExpNode*)arg)->vtype;
    if (argtype == unknownType || argtype == NULL || itypeGetTypeDcl(argtype)->tag == VoidTag)
        return 0;
    // Exactly T: the same type. A reference held by T may differ in its lifetime,
    // as it does for '&value' written
    if (itypeIsSame(ref->vtexp, argtype))
        return 1;
    INode *given = itypeGetTypeDcl(argtype);
    if (held->tag != given->tag || (held->tag != RefTag && held->tag != ArrayRefTag))
        return 0;
    RefNode *a = (RefNode*)held;
    RefNode *b = (RefNode*)given;
    return a->marks == b->marks && itypeIsSame(a->vtexp, b->vtexp)
        && permIsSame(a->perm, b->perm) && itypeIsSame(a->region, b->region);
}

static int borrowLendSelectingOn = 0;

void borrowLendSelecting(int on) {
    borrowLendSelectingOn = on;
}

int borrowLendOffered(INode *arg, INode *parmtype) {
    return borrowLendSelectingOn && borrowLendMatches(arg, parmtype);
}

// A named constant has no place to borrow from ('&Five' is refused), so what is
// lent of one, or of a field or element of one, is a copy of its value, a
// temporary. A constant array or string is borrowed where it is (borrowIsConstLit)
static void borrowLendConst(TypeCheckState *pstate, INode **argp) {
    if (borrowIsConstLit(*argp))
        return;
    INode **place = argp;
    while ((*place)->tag == FldAccessTag || (*place)->tag == ArrIndexTag) {
        uint16_t objtag = iexpGetTypeDcl(((FnCallNode*)*place)->objfn)->tag;
        if (objtag == RefTag || objtag == ArrayRefTag || objtag == PtrTag || objtag == VirtRefTag)
            return;
        place = &((FnCallNode*)*place)->objfn;
    }
    if (!nameUseNames(*place, ConstDclTag))
        return;
    INode *value = *place;
    while (nameUseNames(value, ConstDclTag))
        value = ((ConstDclNode*)nameUseGetDcl((NameUseNode*)value))->value;
    CloneState cstate;
    clonePushState(&cstate, *place, NULL, pstate->scope, NULL, NULL);
    *place = cloneNode(&cstate, value);
    clonePopState();
}

int borrowLendArg(TypeCheckState *pstate, INode **argp, INode *parmtype) {
    if (!borrowLendMatches(*argp, parmtype) || iexpMatches(argp, parmtype, Coercion) != NoMatch)
        return iexpCoerceIn(pstate, argp, parmtype);
    if (litIsUntypedNumber(*argp))
        litAdoptNumberType(argp, itypeGetTypeDcl(((RefNode*)itypeGetTypeDcl(parmtype))->vtexp));
    borrowLendConst(pstate, argp);
    // '&value' with no permission written, so it is inferred as a written borrow's is
    RefNode *borrow = newRefNodeFull(BorrowTag, *argp, borrowRef, unknownType, *argp);
    // The flags of a reference type are not a borrow's (FlagSuffix would be read from them)
    borrow->flags = 0;
    *argp = (INode*)borrow;
    borrowCheck(pstate, (RefNode**)argp, 1);
    // The borrow is coerced as a written one is
    return iexpCoerceIn(pstate, argp, parmtype);
}

// Walk the place a borrow points at, checking that its value was not moved out.
// The place itself is not read, so a reference the place is reached through is
// loaded as a value (a pointer) rather than read through: the variable at the
// root must not be moved out or hollowed. It may be uninitialized, so that a
// method taking it '&mut' can fill it in.
static void borrowFlowPlace(FlowState *fstate, INode **placep, int writable) {
    INode *place = *placep;
    if (isNameUseNode(place) && isExpNode(place)) {
        nameuseFlowBorrowed(fstate, (NameUseNode**)placep);
        return;
    }
    // A place rooted in a temporary -- '&make()', '&make().x', '&*make()',
    // which a method borrowing its receiver builds -- borrows it until its
    // statement's end (flowTempRead, flowTempBorrowed)
    switch (place->tag) {
    case DerefTag:
        flowLoadValue(fstate, &((StarNode *)place)->vtexp);
        flowTempRead(&((StarNode *)place)->vtexp);
        break;
    case FldAccessTag:
    case ArrIndexTag:
    {
        FnCallNode *access = (FnCallNode *)place;
        uint16_t objtag = iexpGetTypeDcl(access->objfn)->tag;
        if (objtag == RefTag || objtag == ArrayRefTag || objtag == PtrTag || objtag == VirtRefTag) {
            flowLoadValue(fstate, &access->objfn);
            flowTempRead(&access->objfn);
        }
        else
            borrowFlowPlace(fstate, &access->objfn, writable);
        if (place->tag == ArrIndexTag)
            flowIndexArgs(fstate, access);
        break;
    }
    case CastTag:
        if (!(place->flags & FlagConvert)) {
            borrowFlowPlace(fstate, &((CastNode *)place)->exp, writable);
            break;
        }
        flowLoadValue(fstate, placep);
        flowTempBorrowed(placep);
        break;
    // A temporary borrowed, or a part of one: kept in a slot to its statement's end
    default:
        // An assignment's value is a copy of what it stored (the manual's left
        // assignment), so a write through the borrow lands on the copy: nothing
        // the program sees for a copy type, the target's own storage for a type
        // that moves. Refused; a read-only borrow of it stays.
        if (writable && flowGivesStored(place))
            errorMsgNode(place, ErrorWriteCopy,
                "The value of an assignment is a copy of what it stored, so writing through a borrow of it would not write to the target. Assign first and then write to the target.");
        flowLoadValue(fstate, placep);
        flowTempBorrowed(placep);
        break;
    }
}

// Perform data flow analysis on a borrow: what it borrows must not be moved out.
// No aliasing of borrows is tracked.
void borrowFlow(FlowState *fstate, RefNode **nodep) {
    borrowFlowPlace(fstate, &(*nodep)->vtexp, flowLendWritable((INode *)*nodep));
    // What generation's lending of a local to a call asks (VarFlowLend)
    flowLendNote((*nodep)->vtexp, flowLendWritable((INode *)*nodep));
}
