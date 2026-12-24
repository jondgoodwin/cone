/** Generic Type node handling
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "ir.h"

#include <stdio.h>
#include <string.h>
#include <assert.h>

// Return node's type's declaration node
// (Note: only use after it has been type-checked)
INode *itypeGetTypeDcl(INode *type) {
    assert(isTypeNode(type));
    // A caller whose slot may hold a name of something other than a type, on
    // a path that has reported it, asks isTypeNode before coming here
    // (refRegionCheck, regionDcl)
    while (1) {
        if (isNameUseNode(type) && isTypeNode(type))
            type = nameUseGetDcl((NameUseNode *)type);
        // A type alias stands for a type expression, and a name use bound to one
        // already answers for its target, so this is the alias reached directly
        else if (type->tag == AliasDclTag)
            type = ((AliasDclNode *)type)->target;
        else
            return type;
    }
}

// Return node's type's declaration node (or vtexp if a ref or ptr)
INode *itypeGetDerefTypeDcl(INode *node) {
    INode *typnode = itypeGetTypeDcl(node);
    if (typnode->tag == RefTag || typnode->tag == VirtRefTag)
        return itypeGetTypeDcl(((RefNode*)typnode)->vtexp);
    else if (typnode->tag == PtrTag)
        return itypeGetTypeDcl(((StarNode*)typnode)->vtexp);
    return typnode;
}

// Set when an answer reached a struct that cannot give a final one: a struct
// still being asked (a cycle through owning references or pointers) or one
// not yet type checked. A "no" that depended on it is not remembered.
static int itypeCarriesProvisional = 0;

// What itypeCarriesAt asks: any borrowed reference; one of a lifetime that
// ends (itypeCarriesEndingBorrow); a writable one a store can go through
// (itypeCarriesWritableBorrow)
enum { CarriesAnyBorrow = 0, CarriesEndingBorrow = 1, CarriesWritableBorrow = 2 };

static int itypeCarriesAt(INode *type, int ending);

// 'ending' says which question, each remembered apart
static int itypeStructCarriesBorrow(StructNode *type, int ending) {
    uint8_t *memo = ending == CarriesWritableBorrow ? &type->carrieswritable
        : ending ? &type->carriesending : &type->carriesborrow;
    switch (*memo) {
    case CarriesBorrowYes:
        return 1;
    case CarriesBorrowNo:
        return 0;
    case CarriesBorrowAsking:
        // Reached again round a cycle: whatever this struct carries is found
        // where it was first asked, so the loop adds nothing
        itypeCarriesProvisional = 1;
        return 0;
    default:
        break;
    }
    int svprovisional = itypeCarriesProvisional;
    itypeCarriesProvisional = 0;
    *memo = CarriesBorrowAsking;

    int carries = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&type->fields, cnt, nodesp)) {
        if (itypeCarriesAt(((IExpNode *)*nodesp)->vtype, ending)) {
            carries = 1;
            break;
        }
    }
    // A closed trait or enum holds whichever of its variants the value is.
    // An open trait's implementors are not known here: a value of one is held
    // only through a reference, which answers for itself.
    if (!carries && type->derived) {
        for (nodesFor(type->derived, cnt, nodesp)) {
            if (itypeCarriesAt(*nodesp, ending)) {
                carries = 1;
                break;
            }
        }
    }

    // A borrow found is final once the struct is checked. A "no" is final only
    // for a checked struct whose answer did not lean on one still being asked.
    if (!(type->flags & TypeChecked))
        itypeCarriesProvisional = 1;
    if (carries && (type->flags & TypeChecked))
        *memo = CarriesBorrowYes;
    else if (!carries && !itypeCarriesProvisional)
        *memo = CarriesBorrowNo;
    else
        *memo = CarriesBorrowUnknown;
    itypeCarriesProvisional |= svprovisional;
    return carries;
}

static int itypeCarriesAt(INode *type, int ending) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    // A name, or an alias, answers for the type it stands for. One that names
    // no type -- a generic's parameter in its template -- answers nothing.
    case NameUseTag:
        return isTypeNode(type) ? itypeCarriesAt(itypeGetTypeDcl(type), ending) : 0;
    case AliasDclTag:
        return itypeCarriesAt(((AliasDclNode *)type)->target, ending);
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        // A borrowed reference to a function is global: a function is never
        // a local, so its borrow can neither dangle nor hold anything frozen.
        // A key is no borrow: its invariant lifetime ends nowhere, and what it
        // names lives in its arena. A ''static' borrow's lifetime ends nowhere
        // either: asked of a lifetime that ends, it answers for what it points
        // at only, as an owning reference does.
        if (itypeGetTypeDcl(ref->region) == borrowRef) {
            // A read-only borrow is no way through for a store, nor a virtual one
            // (a closure's capture of a variable is the one read-only borrow a
            // store goes through: the body writes through a '&mut' the variable holds)
            if (ending == CarriesWritableBorrow)
                return (permGetFlags(ref->perm) & MayWrite)
                    || (ref->capture && itypeCarriesAt(ref->vtexp, ending));
            if (ending && ref->lifename == staticLifeName)
                return itypeCarriesAt(ref->vtexp, ending);
            return !lifeIsInvariant(ref->lifename)
                && !(type->tag == RefTag && isTypeNode(ref->vtexp)
                && itypeGetTypeDcl(ref->vtexp)->tag == FnSigTag);
        }
        return itypeCarriesAt(ref->vtexp, ending);
    }
    case PtrTag:
        return itypeCarriesAt(((StarNode *)type)->vtexp, ending);
    case ArrayTag:
        return itypeCarriesAt(arrayElemType(type), ending);
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (itypeCarriesAt(*nodesp, ending))
                return 1;
        }
        return 0;
    }
    case StructTag:
        return itypeStructCarriesBorrow((StructNode *)type, ending);
    default:
        return 0;
    }
}

// May a value of this type hold a borrowed reference?
int itypeCarriesBorrow(INode *type) {
    return itypeCarriesAt(type, 0);
}

// May a value of this type hold a borrow of a lifetime that ends: one that is
// not ''static'?
int itypeCarriesEndingBorrow(INode *type) {
    return itypeCarriesAt(type, CarriesEndingBorrow);
}

// May a value of this type hold a writable borrowed reference, one a store
// can go through (itypeWritableBorrowDepth)? Remembered per struct.
static int itypeCarriesWritableBorrow(INode *type) {
    return itypeCarriesAt(type, CarriesWritableBorrow);
}

int itypeIsArena(INode *type) {
    INode *dcl = type ? itypeGetTypeDcl(type) : NULL;
    return dcl && dcl->tag == StructTag && ((StructNode *)dcl)->lends == LendsNoLoanMut;
}

// Is this the object behind a virtual reference: a trait or a function type,
// which a value of any implementing type may be?
static int itypeIsOpenObject(INode *type) {
    INode *dcl = type ? itypeGetTypeDcl(type) : NULL;
    return dcl && (dcl->tag == FnSigTag
        || (dcl->tag == StructTag && (dcl->flags & TraitType) && !(dcl->flags & EnumType)));
}

// Can a place of this type hold a borrow stored into it? The one question
// behind both ways a store is checked: the call-side filter (lifeCarry) and a
// signature's own check (loanStoredApart), elided or named alike. A type that
// shows no borrow takes none; an arena always does, it holds them through raw
// memory its type does not show, and an object of a type not seen is assumed to.
int itypeMayHoldStoredBorrow(INode *type) {
    return itypeIsArena(type) || itypeIsOpenObject(type) || itypeCarriesBorrow(type);
}

// Is it certain that no value of this type can hold a borrowed reference, of
// any lifetime, anywhere a store can reach? Stricter than !itypeCarriesBorrow:
// a type it cannot see all of answers no -- a type parameter, an open trait
// (whose implementers may hold anything), an opaque struct, a closure, a
// virtual reference -- and so does any borrowed reference. A number, and a
// struct, tuple, array, enum, pointer or owning reference made only of such
// types, answers yes. Asked only of a call that may store through one of its
// arguments, so the answer is not remembered.
#define NoBorrowMaxDepth 16
static INode *noBorrowAsking[NoBorrowMaxDepth];
static int noBorrowDepth = 0;

int itypeHoldsNoBorrow(INode *type) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? itypeHoldsNoBorrow(itypeGetTypeDcl(type)) : 0;
    case AliasDclTag:
        return itypeHoldsNoBorrow(((AliasDclNode *)type)->target);
    case IntNbrTag:
    case UintNbrTag:
    case FloatNbrTag:
    case EnumTag:
        return 1;
    case RefTag:
    case ArrayRefTag:
        // A borrow of a function is global, and a function has no environment
        if (itypeGetTypeDcl(((RefNode *)type)->region) == borrowRef)
            return type->tag == RefTag && isTypeNode(((RefNode *)type)->vtexp)
                && itypeGetTypeDcl(((RefNode *)type)->vtexp)->tag == FnSigTag;
        return itypeHoldsNoBorrow(((RefNode *)type)->vtexp);
    case PtrTag:
        return itypeHoldsNoBorrow(((StarNode *)type)->vtexp);
    case ArrayTag:
        return itypeHoldsNoBorrow(arrayElemType(type));
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (!itypeHoldsNoBorrow(*nodesp))
                return 0;
        }
        return 1;
    }
    case StructTag:
    {
        StructNode *st = (StructNode *)type;
        // An arena ('NoLoanMut') holds what is stored in it through raw memory
        // its fields do not show (Bug 51)
        if (st->lends == LendsNoLoanMut)
            return 0;
        // An open trait or an opaque struct holds what its implementers or
        // its hidden fields do, which is not known here
        if (((st->flags & TraitType) && !(st->flags & EnumType)) || (st->flags & (DeclaredOpaque | OpaqueType)))
            return 0;
        if (!(st->flags & TypeChecked) || itypeCarriesBorrow(type))
            return 0;
        // Reached again round a cycle: what it holds is found where it was
        // first asked
        for (int i = 0; i < noBorrowDepth; ++i) {
            if (noBorrowAsking[i] == type)
                return 1;
        }
        if (noBorrowDepth == NoBorrowMaxDepth)
            return 0;
        noBorrowAsking[noBorrowDepth++] = type;
        int none = 1;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&st->fields, cnt, nodesp)) {
            if (!itypeHoldsNoBorrow(((IExpNode *)*nodesp)->vtype)) {
                none = 0;
                break;
            }
        }
        if (none && st->derived) {
            for (nodesFor(st->derived, cnt, nodesp)) {
                if (!itypeHoldsNoBorrow(*nodesp)) {
                    none = 0;
                    break;
                }
            }
        }
        --noBorrowDepth;
        return none;
    }
    default:
        return 0;
    }
}

// Can a borrowed reference whose referent is 'want' be stored somewhere in a
// value of type 'type': does it hold, anywhere a store can reach (a field, a
// variant, an element, through an owning reference or a pointer), a borrowed
// reference to that type, or to a trait, which a borrow of any implementer
// becomes? 'want' is a type declaration. Asked only of a call that may store
// through one of its arguments, so the answer is not remembered.
#define HoldsBorrowMaxDepth 16
static INode *holdsBorrowAsking[HoldsBorrowMaxDepth];
static int holdsBorrowDepth = 0;

int itypeHoldsBorrowOf(INode *type, INode *want) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? itypeHoldsBorrowOf(itypeGetTypeDcl(type), want) : 0;
    case AliasDclTag:
        return itypeHoldsBorrowOf(((AliasDclNode *)type)->target, want);
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        INode *referent = ((RefNode *)type)->vtexp;
        if (itypeGetTypeDcl(((RefNode *)type)->region) == borrowRef && isTypeNode(referent)) {
            INode *refdcl = itypeGetTypeDcl(referent);
            if (refdcl == want || (refdcl->tag == StructTag && (refdcl->flags & TraitType))
                || (want->tag == ArrayTag && itypeGetTypeDcl(arrayElemType(want)) == refdcl))
                return 1;
        }
        return itypeHoldsBorrowOf(referent, want);
    }
    case PtrTag:
        return itypeHoldsBorrowOf(((StarNode *)type)->vtexp, want);
    case ArrayTag:
        return itypeHoldsBorrowOf(arrayElemType(type), want);
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (itypeHoldsBorrowOf(*nodesp, want))
                return 1;
        }
        return 0;
    }
    case StructTag:
    {
        if (!itypeCarriesBorrow(type))
            return 0;
        for (int i = 0; i < holdsBorrowDepth; ++i) {
            if (holdsBorrowAsking[i] == type)
                return 0;
        }
        if (holdsBorrowDepth == HoldsBorrowMaxDepth)
            return 1;
        holdsBorrowAsking[holdsBorrowDepth++] = type;
        int holds = 0;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&((StructNode *)type)->fields, cnt, nodesp)) {
            if (itypeHoldsBorrowOf(((IExpNode *)*nodesp)->vtype, want)) {
                holds = 1;
                break;
            }
        }
        if (!holds && ((StructNode *)type)->derived) {
            for (nodesFor(((StructNode *)type)->derived, cnt, nodesp)) {
                if (itypeHoldsBorrowOf(*nodesp, want)) {
                    holds = 1;
                    break;
                }
            }
        }
        --holdsBorrowDepth;
        return holds;
    }
    default:
        return 0;
    }
}

// Can a call leave a holder of type 'holder' holding a borrow of a value 'x'
// it was lent? Only if the holder can hold a borrow whose target type is
// reachable inside x: x's own type, its fields and elements, and what it owns
// through owning references and pointers (a borrow's referent is followed too,
// to be safe). The holder is walked transitively. A type this cannot see all of
// (a type parameter, an open trait, an opaque struct, a virtual reference, a
// closure, an arena, a walk past the limits) is taken to hold, in the holder,
// and to reach anything, in x, so the answer is conservative. Both are type
// declarations. Not remembered.
#define InsideMax 48
// What itypeMayHoldBorrowOwned collects: asked of a whole program's state (a UI's every
// table), and a limit met is a call refused
#define InsideOwnedMax 512
typedef struct InsideSet {
    INode *types[InsideOwnedMax];
    int cnt;
    int unseen;
    int readonly;   // the loan is a read-only one
    int owned;      // follow no borrowed reference in 'x' (itypeMayHoldBorrowOwned)
    INode *whole;   // the one type asked of as a whole, or NULL (itypeMayHoldBorrowOfWhole)
    INode *asking[HoldsBorrowMaxDepth];
    int askcnt;
    // The closure capture through which 'insideHolds' answered yes, else NULL
    ClosureInfo *byclo;
    ClosureCap *bycap;
} InsideSet;

static void insideCollect(InsideSet *set, INode *type) {
    if (type == NULL || set->unseen) {
        set->unseen |= type == NULL;
        return;
    }
    switch (type->tag) {
    case NameUseTag:
        if (!isTypeNode(type)) {
            set->unseen = 1;
            return;
        }
        type = itypeGetTypeDcl(type);
        if (type == NULL || type->tag == NameUseTag) {
            set->unseen = 1;
            return;
        }
        insideCollect(set, type);
        return;
    case AliasDclTag:
        insideCollect(set, ((AliasDclNode *)type)->target);
        return;
    default:
        break;
    }
    for (int i = 0; i < set->cnt; ++i) {
        if (set->types[i] == type)
            return;
    }
    if (set->cnt == (set->owned ? InsideOwnedMax : InsideMax)) {
        set->unseen = 1;
        return;
    }
    set->types[set->cnt++] = type;
    switch (type->tag) {
    case IntNbrTag:
    case UintNbrTag:
    case FloatNbrTag:
    case EnumTag:
        return;
    case VirtRefTag:
        // A borrowed virtual reference is held as a shared reference is: a borrow of the place
        // that holds it is no borrow of what it points at (a copy carries the loans it holds).
        // Any other virtual reference, or a writable one, reaches a type that is not seen
        if (itypeGetTypeDcl(((RefNode *)type)->region) == borrowRef
                && (set->owned
                    || (!(permGetFlags(((RefNode *)type)->perm) & MayWrite) && !permIsLock(((RefNode *)type)->perm))))
            return;
        set->unseen = 1;
        return;
    case RefTag:
    case ArrayRefTag:
        // A borrow of a place is not a borrow of what a shared reference inside it points at:
        // a copy of that reference carries the loans it holds, not the borrow of the place
        // ('&held' for a 'held: &Shape' is no borrow of the 'Shape'); only a way through a
        // writable one is a reborrow that lasts no longer than the borrow of the place
        if (itypeGetTypeDcl(((RefNode *)type)->region) == borrowRef
                && (set->owned
                    || (!(permGetFlags(((RefNode *)type)->perm) & MayWrite) && !permIsLock(((RefNode *)type)->perm))))
            return;
        insideCollect(set, ((RefNode *)type)->vtexp);
        return;
    case PtrTag:
        insideCollect(set, ((StarNode *)type)->vtexp);
        return;
    case ArrayTag:
        insideCollect(set, arrayElemType(type));
        return;
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp))
            insideCollect(set, *nodesp);
        return;
    }
    case StructTag: {
        StructNode *st = (StructNode *)type;
        if (st->lends == LendsNoLoanMut || ((st->flags & TraitType) && !(st->flags & EnumType))
                || (st->flags & (DeclaredOpaque | OpaqueType)) || !(st->flags & TypeChecked)) {
            set->unseen = 1;
            return;
        }
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&st->fields, cnt, nodesp))
            insideCollect(set, ((IExpNode *)*nodesp)->vtype);
        if (st->derived) {
            for (nodesFor(st->derived, cnt, nodesp))
                insideCollect(set, *nodesp);
        }
        return;
    }
    case FnSigTag:
    case VoidTag:
        // A function pointer has no environment; a closure is a struct
        return;
    default:
        set->unseen = 1;
        return;
    }
}

// Is a borrow of a 't' one that a slot for a borrow of 'dcl' may hold? A reference
// type is a node per spelling, so one is compared by its parts, whatever its permission
// and lifetime: a borrow of a '&str' field is a '&&str'. A tuple, pointer or function
// pointer type is compared by its parts too
static int insideSameType(INode *t, INode *dcl) {
    if (t == dcl)
        return 1;
    if (t->tag != dcl->tag)
        return 0;
    if (t->tag != RefTag && t->tag != ArrayRefTag && t->tag != VirtRefTag)
        return itypeIsSame(t, dcl);
    RefNode *a = (RefNode *)t;
    RefNode *b = (RefNode *)dcl;
    return itypeGetTypeDcl(a->region) == itypeGetTypeDcl(b->region)
        && insideSameType(itypeGetTypeDcl(a->vtexp), itypeGetTypeDcl(b->vtexp));
}

static int insideIsReached(InsideSet *set, INode *dcl) {
    // A '&str' views bytes, as a '&Array[u8]' does: a String's, a 'List[u8]''s,
    // an array's
    if (dcl == (INode *)strTypeDcl)
        dcl = itypeGetTypeDcl(itypeLenBodyElem(dcl));
    for (int i = 0; i < set->cnt; ++i) {
        INode *t = set->types[i];
        if (insideSameType(t, dcl))
            return 1;
        if (t->tag == ArrayTag && insideSameType(itypeGetTypeDcl(arrayElemType(t)), dcl))
            return 1;
        if (dcl->tag == ArrayTag && insideSameType(t, itypeGetTypeDcl(arrayElemType(dcl))))
            return 1;
    }
    return 0;
}

// May a borrow of an 'x' be viewed as one of the trait 'trait'? No where 'x'
// lacks a field the trait names, or a method meeting an abstract one it asks (a
// match needs more: this only rules out, and builds no vtable); a closed enum
// only as its own variants
static int insideMayView(INode *x, StructNode *trait) {
    INode **nodesp;
    uint32_t cnt;
    if (x == (INode *)trait)
        return 1;
    if (x->tag != StructTag || trait->tag != StructTag)
        return 0;
    if (trait->flags & EnumType) {
        if (trait->derived) {
            for (nodesFor(trait->derived, cnt, nodesp)) {
                if (itypeGetTypeDcl(*nodesp) == x)
                    return 1;
            }
        }
        return 0;
    }
    StructNode *strnode = (StructNode *)x;
    for (nodelistFor(&trait->fields, cnt, nodesp)) {
        if (namespaceFind(&strnode->namespace, ((FieldDclNode *)*nodesp)->namesym) == NULL)
            return 0;
    }
    for (nodelistFor(&trait->nodelist, cnt, nodesp)) {
        FnDclNode *meth = (FnDclNode *)*nodesp;
        if ((*nodesp)->tag != FnDclTag || !((*nodesp)->flags & FlagMethFld) || meth->value != NULL)
            continue;
        INode *found = namespaceFind(&strnode->namespace, meth->namesym);
        if (found == NULL || found->tag == FieldDclTag || iNsTypeFindVrefMethod(found, meth, NULL) == NULL)
            return 0;
    }
    return 1;
}

static int insideHolds(InsideSet *set, INode *type);

// Can what a closure's capture borrows be stored into? 'type' is the capture
// field's, a borrow: the borrow itself is never replaced, so only a referent
// that carries borrows, or hides what it holds, is a way in
static int insideHoldsCapture(InsideSet *set, INode *type, VarDclNode *var) {
    INode *ref = itypeGetTypeDcl(type);
    if (ref == NULL || (ref->tag != RefTag && ref->tag != ArrayRefTag))
        return insideHolds(set, type);
    INode *referent = ((RefNode *)ref)->vtexp;
    if (!isTypeNode(referent))
        return 1;
    // A variable that cannot be assigned (a parameter, a 'let') and holds a
    // reference is not replaced by the body: only what is written through that
    // reference is a way in. A read-only reference is still followed to what it
    // refers to, because a shared owner ('Rc[mut, T]') can be copied out of it
    // and written through the copy
    INode *rdcl = itypeGetTypeDcl(referent);
    INode *vperm = var && var->perm ? itypeGetTypeDcl(var->perm) : NULL;
    if (rdcl != NULL && (rdcl->tag == RefTag || rdcl->tag == ArrayRefTag) && vperm != NULL
        && vperm->tag == PermTag && !(permGetFlags(vperm) & MayWrite)) {
        return insideHoldsCapture(set, referent, NULL);
    }
    INode *refdcl = itypeGetTypeDcl(referent);
    if (refdcl != NULL && !itypeIsArena(refdcl) && !itypeCarriesBorrow(refdcl))
        return 0;
    return insideHolds(set, referent);
}

static int insideHolds(InsideSet *set, INode *type) {
    if (type == NULL)
        return 1;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? insideHolds(set, itypeGetTypeDcl(type)) : 1;
    case AliasDclTag:
        return insideHolds(set, ((AliasDclNode *)type)->target);
    case IntNbrTag:
    case UintNbrTag:
    case FloatNbrTag:
    case EnumTag:
        return 0;
    case VirtRefTag:
        // A writable borrowed one is a way to store into the object behind it,
        // whose type is not seen: any field of it may hold a borrow of 'x'
        if (itypeGetTypeDcl(((RefNode *)type)->region) == borrowRef
            && (permGetFlags(((RefNode *)type)->perm) & MayWrite))
            return 1;
        // Asked of a whole 'x', a borrowed one holds a borrow of it only
        // where 'x' may be viewed as its trait
        if (set->whole && itypeGetTypeDcl(((RefNode *)type)->region) == borrowRef) {
            INode *trait = itypeGetTypeDcl(((RefNode *)type)->vtexp);
            return trait == NULL || insideMayView(set->whole, (StructNode *)trait);
        }
        // Asked of what is reached, a borrowed one holds a borrow of a part only where some
        // type reached may be viewed as its trait: a borrow through it is of a type that
        // implements the trait
        if (itypeGetTypeDcl(((RefNode *)type)->region) == borrowRef) {
            INode *trait = itypeGetTypeDcl(((RefNode *)type)->vtexp);
            if (trait == NULL || trait->tag != StructTag || !(trait->flags & TraitType))
                return 1;
            for (int i = 0; i < set->cnt; ++i) {
                if (insideMayView(set->types[i], (StructNode *)trait))
                    return 1;
            }
            return 0;
        }
        return 1;
    case RefTag:
    case ArrayRefTag: {
        INode *referent = ((RefNode *)type)->vtexp;
        if (itypeGetTypeDcl(((RefNode *)type)->region) == borrowRef) {
            // A read-only borrow cannot be made writable, so a plain '&mut'
            // slot holds no read-only loan; what it points at is still asked
            int slotshut = set->readonly && (permGetFlags(((RefNode *)type)->perm) & MayWrite)
                && !permIsLock(((RefNode *)type)->perm);
            if (!isTypeNode(referent))
                return 1;
            INode *refdcl = itypeGetTypeDcl(referent);
            // An open trait's slot may hold a borrow of any type; asked of owned storage, a
            // closed enum's ('&Option[Font]') holds only one of that enum, found by name
            if (!slotshut && (refdcl == NULL
                    || (refdcl->tag == StructTag && (refdcl->flags & TraitType)
                        && (set->whole ? insideMayView(set->whole, (StructNode *)refdcl)
                            : !(set->owned && (refdcl->flags & EnumType))))
                    || insideIsReached(set, refdcl)))
                return 1;
            // What a borrow points at is a way to store only if it holds
            // borrows itself (a '&str' holds none, whatever 'str' is made of)
            if (refdcl != NULL && !itypeIsArena(refdcl) && !itypeCarriesBorrow(refdcl))
                return 0;
        }
        return insideHolds(set, referent);
    }
    case PtrTag:
        return insideHolds(set, ((StarNode *)type)->vtexp);
    case ArrayTag:
        return insideHolds(set, arrayElemType(type));
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (insideHolds(set, *nodesp))
                return 1;
        }
        return 0;
    }
    case StructTag: {
        StructNode *st = (StructNode *)type;
        // Asked of a whole 'x': nor does an open trait reached other than
        // through a reference ('List's '*MemRegion'), what is stored through a
        // raw pointer having to be global
        if (set->whole && (st->lends == LendsNoLoanMut || ((st->flags & TraitType) && !(st->flags & EnumType))))
            return 0;
        if (st->lends == LendsNoLoanMut || ((st->flags & TraitType) && !(st->flags & EnumType))
                || (st->flags & (DeclaredOpaque | OpaqueType)) || !(st->flags & TypeChecked))
            return 1;
        if (!itypeCarriesBorrow(type))
            return 0;
        for (int i = 0; i < set->askcnt; ++i) {
            if (set->asking[i] == type)
                return 0;
        }
        if (set->askcnt == HoldsBorrowMaxDepth)
            return 1;
        set->asking[set->askcnt++] = type;
        int holds = 0;
        INode **nodesp;
        uint32_t cnt;
        // A closure's capture slot is no way in, asked of owned storage or of a
        // borrow lent beside it: only the compiler fills it, with a borrow of
        // the variable the literal names (typeLitNewClosure), and the body
        // cannot assign it, so what is asked is the referent. A '&mut u32'
        // capture is no place for a borrow of a 'u32' the lent value reaches;
        // a 'List[&str]' it points at is. A state entry is a field as any
        // other is
        ClosureInfo *clo = closureOfStruct(type);
        for (nodelistFor(&st->fields, cnt, nodesp)) {
            ClosureCap *cap = NULL;
            for (uint32_t i = 0; clo && i < clo->ncaps; ++i) {
                if (clo->caps[i].field == (FieldDclNode *)*nodesp)
                    cap = &clo->caps[i];
            }
            INode *vtype = ((IExpNode *)*nodesp)->vtype;
            if (cap && !cap->state ? insideHoldsCapture(set, vtype, cap->dcl) : insideHolds(set, vtype)) {
                holds = 1;
                if (cap) {
                    set->byclo = clo;
                    set->bycap = cap;
                }
                break;
            }
        }
        if (!holds && st->derived) {
            for (nodesFor(st->derived, cnt, nodesp)) {
                if (insideHolds(set, *nodesp)) {
                    holds = 1;
                    break;
                }
            }
        }
        --set->askcnt;
        return holds;
    }
    case FnSigTag:
    case VoidTag:
        return 0;
    default:
        return 1;
    }
}

// Is this a closure that can store no borrow whatever is lent beside it, the
// lent type being only partly seen? Each capture is a borrow of a variable the
// compiler fills, so it is asked as insideHoldsCapture asks it, by what the
// variable holds and what can be written through it: a variable the body
// cannot assign, holding a reference, is no slot, but what the reference
// refers to is still asked, read-only or not: a shared owner copied out of a
// read-only reference is written through. Every state entry must hold no borrow
static int closureHoldsNoStoredBorrow(INode *holder) {
    INode *dcl = itypeGetTypeDcl(holder);
    ClosureInfo *clo = dcl && dcl->tag == StructTag ? closureOfStruct(dcl) : NULL;
    if (clo == NULL)
        return 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&((StructNode *)dcl)->fields, cnt, nodesp)) {
        ClosureCap *cap = NULL;
        for (uint32_t i = 0; i < clo->ncaps; ++i) {
            if (clo->caps[i].field == (FieldDclNode *)*nodesp)
                cap = &clo->caps[i];
        }
        INode *vtype = ((IExpNode *)*nodesp)->vtype;
        if (cap == NULL || cap->state) {
            if (!itypeHoldsNoBorrow(vtype))
                return 0;
            continue;
        }
        INode *slot = itypeGetTypeDcl(vtype);
        if (slot == NULL || (slot->tag != RefTag && slot->tag != ArrayRefTag) || !isTypeNode(((RefNode *)slot)->vtexp))
            return 0;
        INode *var = ((RefNode *)slot)->vtexp;
        INode *vdcl = itypeGetTypeDcl(var);
        INode *vperm = cap->dcl && cap->dcl->perm ? itypeGetTypeDcl(cap->dcl->perm) : NULL;
        if (vdcl != NULL && (vdcl->tag == RefTag || vdcl->tag == ArrayRefTag) && vperm != NULL
            && vperm->tag == PermTag && !(permGetFlags(vperm) & MayWrite)) {
            RefNode *r = (RefNode *)vdcl;
            if (!isTypeNode(r->vtexp) || !itypeHoldsNoBorrow(r->vtexp))
                return 0;
            continue;
        }
        if (!itypeHoldsNoBorrow(var))
            return 0;
    }
    return 1;
}

static int insideAsk(INode *holder, INode *x, int readonly, int owned, ClosureInfo **byclo, ClosureCap **bycap) {
    if (byclo) {
        *byclo = NULL;
        *bycap = NULL;
    }
    if (itypeHoldsNoBorrow(holder))
        return 0;
    if (!owned) {
        if (closureHoldsNoStoredBorrow(holder))
            return 0;
    }
    InsideSet set;
    set.byclo = NULL;
    set.bycap = NULL;
    set.readonly = readonly;
    set.owned = owned;
    set.whole = NULL;
    set.cnt = 0;
    set.unseen = 0;
    set.askcnt = 0;
    insideCollect(&set, x);
    if (set.unseen)
        return 1;
    int holds = insideHolds(&set, holder);
    if (holds && byclo) {
        *byclo = set.byclo;
        *bycap = set.bycap;
    }
    return holds;
}

int itypeMayHoldBorrowInside(INode *holder, INode *x, int readonly) {
    return insideAsk(holder, x, readonly, 0, NULL, NULL);
}

// Can 'holder' hold a borrow of an 'x' itself, not of a part of one? Asked of
// 'insideHolds' with 'x' the only type reached. What an arena holds its type
// does not show, and a borrow reached through a parameter may not be stored in
// one (loanArenaNodeBarred), so an arena holds none of it
static int itypeMayHoldBorrowOfWhole(INode *holder, INode *x) {
    if (itypeHoldsNoBorrow(holder))
        return 0;
    InsideSet set;
    set.byclo = NULL;
    set.bycap = NULL;
    set.readonly = 0;
    set.owned = 0;
    set.cnt = 1;
    set.unseen = 0;
    set.askcnt = 0;
    set.types[0] = set.whole = itypeGetTypeDcl(x);
    return set.whole == NULL || insideHolds(&set, holder);
}

int itypeMayHoldBorrowOwned(INode *holder, INode *x, int readonly, struct ClosureInfo **byclo, struct ClosureCap **bycap) {
    return insideAsk(holder, x, readonly, 1, byclo, bycap);
}

// How many writable borrows deep a store into a value of this type can reach,
// at most 'most': 0 when it holds no writable borrowed reference whose
// referent can hold a borrow; else one more than what such a referent reaches
// in turn. A field, a variant, an element, and what an owning reference or a
// pointer owns are the value's own; a read-only borrow is no way through.
// The structs being asked, each with the depth left when it was asked: a type
// reaching itself through what it owns adds nothing round the loop, and one
// reaching itself through a writable borrow is asked again with one less, so
// it ends at 'most'. Asked only of a call that may store through an argument,
// so the answer is not remembered.
#define WritableAskingMax 16
static INode *writableAsking[WritableAskingMax];
static int writableAskingMost[WritableAskingMax];
static int writableAskingCnt = 0;

// Does a value of this type hold a writable borrowed virtual reference, in
// itself or in what it reaches, at most 'most' steps away?
static int itypeHoldsWritableObject(INode *type, int most) {
    if (type == NULL || most <= 0)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) && itypeHoldsWritableObject(itypeGetTypeDcl(type), most);
    case AliasDclTag:
        return itypeHoldsWritableObject(((AliasDclNode *)type)->target, most);
    case VirtRefTag:
        if (itypeGetTypeDcl(((RefNode *)type)->region) == borrowRef)
            return (permGetFlags(((RefNode *)type)->perm) & MayWrite) != 0;
        return itypeHoldsWritableObject(((RefNode *)type)->vtexp, most - 1);
    case RefTag:
    case ArrayRefTag:
        return isTypeNode(((RefNode *)type)->vtexp) && itypeHoldsWritableObject(((RefNode *)type)->vtexp, most - 1);
    case PtrTag:
        return itypeHoldsWritableObject(((StarNode *)type)->vtexp, most - 1);
    case ArrayTag:
        return itypeHoldsWritableObject(arrayElemType(type), most - 1);
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (itypeHoldsWritableObject(*nodesp, most - 1))
                return 1;
        }
        return 0;
    }
    case StructTag: {
        StructNode *strnode = (StructNode *)type;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            if (itypeHoldsWritableObject(((IExpNode *)*nodesp)->vtype, most - 1))
                return 1;
        }
        if (strnode->derived) {
            for (nodesFor(strnode->derived, cnt, nodesp)) {
                if (itypeHoldsWritableObject(*nodesp, most - 1))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

// itypeWritableBorrowDepth of the borrow 'reftype', taken to point at a
// 'pointee': its own referent, or the type of the object behind a virtual
// reference
int itypeBorrowStoreDepth(INode *reftype, INode *pointee, int most) {
    RefNode *ref = (RefNode *)reftype;
    if (!isTypeNode(pointee) || !itypeCarriesBorrow(pointee))
        return 0;
    // A closure's capture of a variable (RefNode.capture) is read-only
    // when the body only reads the variable, yet it writes through a
    // '&mut' the variable holds: the way through is one borrow past the
    // variable, to what the variable's type reaches, and none where it
    // reaches no writable borrow. So is a writable virtual reference a
    // read-only view holds: the type check lends it with the permission it has
    if (!(permGetFlags(ref->perm) & MayWrite)) {
        int inner = ref->capture || itypeHoldsWritableObject(pointee, 8)
            ? itypeWritableBorrowDepth(pointee, most - 1) : 0;
        return inner ? 1 + inner : 0;
    }
    return 1 + itypeWritableBorrowDepth(pointee, most - 1);
}

int itypeWritableBorrowDepth(INode *type, int most) {
    if (type == NULL || most <= 0)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? itypeWritableBorrowDepth(itypeGetTypeDcl(type), most) : 0;
    case AliasDclTag:
        return itypeWritableBorrowDepth(((AliasDclNode *)type)->target, most);
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        if (itypeGetTypeDcl(ref->region) != borrowRef)
            return itypeWritableBorrowDepth(ref->vtexp, most);
        // The object behind a virtual reference is of a type not seen: where it
        // can be written, it is assumed to hold a writable borrow of its own
        if (type->tag == VirtRefTag)
            return (permGetFlags(ref->perm) & MayWrite) ? (most < 2 ? most : 2) : 0;
        return itypeBorrowStoreDepth(type, ref->vtexp, most);
    }
    case PtrTag:
        return itypeWritableBorrowDepth(((StarNode *)type)->vtexp, most);
    case ArrayTag:
        return itypeWritableBorrowDepth(arrayElemType(type), most);
    case TTupleTag: {
        int depth = 0;
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            int d = itypeWritableBorrowDepth(*nodesp, most);
            if (d > depth)
                depth = d;
        }
        return depth;
    }
    case StructTag:
    {
        // A struct that can hold no writable borrow anywhere is answered at
        // once, however deep its fields nest (the walk below stops at its cap)
        if (!itypeCarriesBorrow(type) || !itypeCarriesWritableBorrow(type))
            return 0;
        for (int i = 0; i < writableAskingCnt; ++i) {
            if (writableAsking[i] == type && writableAskingMost[i] == most)
                return 0;
        }
        if (writableAskingCnt == WritableAskingMax)
            return most;
        writableAsking[writableAskingCnt] = type;
        writableAskingMost[writableAskingCnt++] = most;
        int depth = 0;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&((StructNode *)type)->fields, cnt, nodesp)) {
            int d = itypeWritableBorrowDepth(((IExpNode *)*nodesp)->vtype, most);
            if (d > depth)
                depth = d;
        }
        if (((StructNode *)type)->derived) {
            for (nodesFor(((StructNode *)type)->derived, cnt, nodesp)) {
                int d = itypeWritableBorrowDepth(*nodesp, most);
                if (d > depth)
                    depth = d;
            }
        }
        --writableAskingCnt;
        return depth;
    }
    default:
        return 0;
    }
}

// Does a value of this type hand over a writable borrow of a referent that may
// hold a borrow of itself? A callee handed such a borrow may store it in what it
// borrows. Only the borrows the value itself holds, not those past them, and
// only the whole of the referent: a borrow of a part of it, stored in it, the
// callee's body is refused (ErrorSelfStore). 'nest' ends a type reaching itself
// through what it owns. An arena is left out: what is stored in it is its own
// (Bug 48's exception).
static int handsSelfBorrow(INode *type, int nest) {
    if (type == NULL || nest > 8)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) && handsSelfBorrow(itypeGetTypeDcl(type), nest + 1);
    case AliasDclTag:
        return handsSelfBorrow(((AliasDclNode *)type)->target, nest + 1);
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        if (itypeGetTypeDcl(ref->region) != borrowRef)
            return handsSelfBorrow(ref->vtexp, nest + 1);
        // A slice's slot for itself is a slice of its element type, found by
        // that type
        return type->tag != VirtRefTag && (permGetFlags(ref->perm) & MayWrite) && isTypeNode(ref->vtexp)
            && itypeCarriesBorrow(ref->vtexp) && !itypeIsArena(ref->vtexp)
            && itypeMayHoldBorrowOfWhole(ref->vtexp, ref->vtexp);
    }
    case PtrTag:
        return handsSelfBorrow(((StarNode *)type)->vtexp, nest + 1);
    case ArrayTag:
        return handsSelfBorrow(arrayElemType(type), nest + 1);
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (handsSelfBorrow(*nodesp, nest + 1))
                return 1;
        }
        return 0;
    }
    case StructTag:
    {
        if (!itypeCarriesBorrow(type) || !itypeCarriesWritableBorrow(type))
            return 0;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&((StructNode *)type)->fields, cnt, nodesp)) {
            if (handsSelfBorrow(((IExpNode *)*nodesp)->vtype, nest + 1))
                return 1;
        }
        if (((StructNode *)type)->derived) {
            for (nodesFor(((StructNode *)type)->derived, cnt, nodesp)) {
                if (handsSelfBorrow(*nodesp, nest + 1))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

int itypeHandsSelfBorrow(INode *type) {
    return handsSelfBorrow(type, 0);
}

// The structs itypeDropReadsBorrow is asking about. A type reaching itself (a
// node owning the next) adds nothing round the loop: what it reads is found
// where it was first asked. The answer decides whether a value stored in an
// arena is a store at all (alloc), so a type it cannot see all of answers yes.
// Not remembered.
#define DropReadsMaxDepth 16
static StructNode *dropReadsAsking[DropReadsMaxDepth];
static int dropReadsDepth = 0;

static int itypeStructDropReadsBorrow(StructNode *type) {
    // An open trait's implementers, or an opaque struct's hidden fields, may
    // finalize anything; a struct not yet checked shows none of its fields
    if (((type->flags & TraitType) && !(type->flags & EnumType)) || (type->flags & (DeclaredOpaque | OpaqueType))
        || !(type->flags & TypeChecked))
        return 1;
    for (int i = 0; i < dropReadsDepth; ++i) {
        if (dropReadsAsking[i] == type)
            return 0;
    }
    if (dropReadsDepth == DropReadsMaxDepth)
        return 1;
    dropReadsAsking[dropReadsDepth++] = type;
    // Its own 'final' may read any borrow it holds but through a raw pointer;
    // what a raw pointer reaches -- a collection's elements -- it finalizes
    INode *final = namespaceFind(&type->namespace, finalName);
    int hasfinal = final && final->tag == FnDclTag;
    // An arena ('NoLoanMut') finalizes every value stored in it, and those may
    // read the borrows they hold, through memory its fields do not show
    int reads = type->lends == LendsNoLoanMut;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&type->fields, cnt, nodesp)) {
        if (reads)
            break;
        INode *ftype = ((IExpNode *)*nodesp)->vtype;
        INode *fdcl = ftype && isTypeNode(ftype) ? itypeGetTypeDcl(ftype) : NULL;
        if (fdcl && fdcl->tag == PtrTag)
            reads = itypeDropReadsBorrow(((StarNode *)fdcl)->vtexp);
        else
            reads = (hasfinal && itypeCarriesBorrow(ftype)) || itypeDropReadsBorrow(ftype);
        if (reads)
            break;
    }
    // An enum dies as whichever of its variants the value is
    if (!reads && type->derived) {
        for (nodesFor(type->derived, cnt, nodesp)) {
            if (itypeDropReadsBorrow(*nodesp)) {
                reads = 1;
                break;
            }
        }
    }
    --dropReadsDepth;
    return reads;
}

// May the death of a value of this type read a borrow it holds, in a finalizer
// of its own or of anything it owns? Only a number, an enum of plain values, a
// raw pointer (which finalizes nothing itself), a borrowed reference, and a
// tuple, array, owning reference or struct made only of those answer no. A
// type it cannot see all of answers yes: a type parameter or a name that is
// no type, an open trait, an opaque struct, a function or closure type.
int itypeDropReadsBorrow(INode *type) {
    if (type == NULL)
        return 1;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? itypeDropReadsBorrow(itypeGetTypeDcl(type)) : 1;
    case AliasDclTag:
        return itypeDropReadsBorrow(((AliasDclNode *)type)->target);
    case IntNbrTag:
    case UintNbrTag:
    case FloatNbrTag:
    case EnumTag:
    case PtrTag:
        return 0;
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        // A borrow's death does nothing; an owner's finalizes what it owns
        if (itypeGetTypeDcl(((RefNode *)type)->region) == borrowRef)
            return 0;
        return itypeDropReadsBorrow(((RefNode *)type)->vtexp);
    case ArrayTag:
        return itypeDropReadsBorrow(arrayElemType(type));
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (itypeDropReadsBorrow(*nodesp))
                return 1;
        }
        return 0;
    }
    case StructTag:
        return itypeStructDropReadsBorrow((StructNode *)type);
    default:
        return 1;
    }
}

// ---- The thread check: may a value of this type cross threads? ----------
//
// A type is bound to its thread when it holds, anywhere -- inline, through an
// owning reference, in an array element, a tuple element or an enum's
// variant -- a reference the rule refuses (refThreadBinds: a borrow, a traced
// reference, an owner that may be aliased without a RaceSafe permission or a
// ThreadSafe region), or a raw pointer, whose target nothing checks. Every
// other type is Sendable (genericTypeIs). The walk goes through owning
// references, because an owner that crosses takes what it points at with it:
// a 'uni' owner of a struct holding a 'mut' reference is bound, and so is an
// 'Arc[imm, T]' owner of one. A struct declaring 'Sendable' is taken at its word,
// except that an instance of a generic one is bound where one of its type
// arguments is. An open trait's implementers are not all known, so a
// reference to one is bound.
//
// A type may reach itself through a reference ('next Uni[Node]'), and a type
// reached through a reference need not be laid out yet, so the walk is the
// same fixed point as itypeCarriesBorrow's: a struct reached again while it is
// being asked adds nothing (what it holds is found where it was first asked),
// and a "not bound" that leaned on such a struct, or on one not yet type
// checked, is not remembered, and is reported as not settled.

static int itypeBoundProvisional = 0;

// Whether a borrow that lives for the whole program is let cross, in the walk
// being made (itypeThreadBoundHow): the walk is the same, but for that one
// reference rule. It answers differently from the answer remembered per
// struct, which is the strict one.
static StaticBorrow itypeStaticHow = StaticOff;

static int itypeThreadBoundAt(INode *type);

// Is one of this instance's type arguments bound to its thread?
static int itypeArgsThreadBound(INode *type) {
    Nodes *args = itypeInstanceTypeArgs(type);
    if (args == NULL)
        return 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(args, cnt, nodesp)) {
        if (itypeThreadBoundAt(*nodesp))
            return 1;
    }
    return 0;
}

// What a reference says of crossing in the walk being made: a borrow that lives
// for the whole program crosses, if it is imm, opaq or uni and what it points
// at does (refStaticCrosses), where the walk lets it
static RefBinds itypeRefBinds(RefNode *ref) {
    RefBinds binds = refThreadBinds(ref);
    if (binds == RefBindsBorrow && refStaticCrosses(ref, itypeStaticHow) == StaticQualifies)
        return RefCrosses;
    return binds;
}

// A trait whose implementers are open-ended: not an enum or other closed one
static int itypeIsOpenTrait(StructNode *type) {
    return (type->flags & TraitType) && !(type->flags & HasTagField);
}

static int itypeStructThreadBound(StructNode *type) {
    // Letting a borrow of the whole program cross can only free a struct the
    // strict walk binds: a "not bound" remembered holds, a "bound" is asked
    // again and not remembered, nor is a "not bound" this walk finds
    uint8_t strict = type->threadbound;
    switch (strict) {
    case CarriesBorrowYes:
        if (itypeStaticHow == StaticOff)
            return 1;
        break;
    case CarriesBorrowNo:
        return 0;
    case CarriesBorrowAsking:
        itypeBoundProvisional = 1;
        return 0;
    default:
        break;
    }
    int svprovisional = itypeBoundProvisional;
    itypeBoundProvisional = 0;
    type->threadbound = CarriesBorrowAsking;

    int bound = 0;
    // (a generic actor's message enum is taken at its word whatever its type
    // arguments, as a non-generic one is: actorCheckAll judges each instance's
    // parameters, naming the actor and the behaviour)
    if (structDeclaresTrait(type, sendableTrait))
        bound = actorIsMessage((INode *)type) ? 0 : itypeArgsThreadBound((INode *)type);
    else if (itypeIsOpenTrait(type))
        bound = 1;
    else {
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&type->fields, cnt, nodesp)) {
            if (itypeThreadBoundAt(((IExpNode *)*nodesp)->vtype)) {
                bound = 1;
                break;
            }
        }
        // A generator also holds what its frame keeps across a 'yield', which
        // is known once its step is walked: until then it is not settled, and
        // is asked again at the end of type check (genericSendableCheckAll,
        // actorCheckAll)
        GenInfo *gen = !bound && yieldAny() ? yieldGenOfStruct((INode *)type) : NULL;
        if (gen) {
            Nodes *vars = yieldFrameVars(gen);
            if (vars == NULL)
                itypeBoundProvisional = 1;
            else {
                for (nodesFor(vars, cnt, nodesp)) {
                    if (itypeThreadBoundAt(((VarDclNode *)*nodesp)->vtype)) {
                        bound = 1;
                        break;
                    }
                }
            }
        }
        // An enum holds whichever of its variants the value is
        if (!bound && type->derived) {
            for (nodesFor(type->derived, cnt, nodesp)) {
                if (itypeThreadBoundAt(*nodesp)) {
                    bound = 1;
                    break;
                }
            }
        }
    }

    if (!(type->flags & TypeChecked))
        itypeBoundProvisional = 1;
    if (itypeStaticHow != StaticOff)
        type->threadbound = strict;
    else if (bound && (type->flags & TypeChecked))
        type->threadbound = CarriesBorrowYes;
    else if (!bound && !itypeBoundProvisional)
        type->threadbound = CarriesBorrowNo;
    else
        type->threadbound = CarriesBorrowUnknown;
    itypeBoundProvisional |= svprovisional;
    return bound;
}

static int itypeThreadBoundAt(INode *type) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? itypeThreadBoundAt(itypeGetTypeDcl(type)) : 0;
    case AliasDclTag:
        return itypeThreadBoundAt(((AliasDclNode *)type)->target);
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        switch (itypeRefBinds((RefNode *)type)) {
        case RefCrossesAll:
            return 0;
        case RefCrosses:
            // A virtual reference marked '+ Sendable' vouches for the value
            // behind it: that was checked where the reference was made
            if (type->tag == VirtRefTag && (((RefNode *)type)->marks & RefMarkSendable))
                return 0;
            return itypeThreadBoundAt(((RefNode *)type)->vtexp);
        default:
            return 1;
        }
    case PtrTag:
        return 1;
    case ArrayTag:
        return itypeThreadBoundAt(arrayElemType(type));
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (itypeThreadBoundAt(*nodesp))
                return 1;
        }
        return 0;
    }
    case StructTag:
        return itypeStructThreadBound((StructNode *)type);
    default:
        return 0;
    }
}

int itypeThreadBoundHow(INode *type, int *settled, StaticBorrow how) {
    int svprovisional = itypeBoundProvisional;
    StaticBorrow svhow = itypeStaticHow;
    itypeBoundProvisional = 0;
    itypeStaticHow = how;
    int bound = itypeThreadBoundAt(type);
    if (settled)
        *settled = bound || !itypeBoundProvisional;
    itypeBoundProvisional = svprovisional;
    itypeStaticHow = svhow;
    return bound;
}

int itypeThreadBound(INode *type, int *settled) {
    return itypeThreadBoundHow(type, settled, StaticOff);
}

// Do a struct's own fields, or an enum's variants, bind it to its thread, as
// they would if it did not declare Sendable? What --report-trust asks of a
// declared Sendable: where nothing binds it, the declaration says only what
// the compiler would conclude itself
int itypeFieldsThreadBound(INode *strnode) {
    StructNode *type = (StructNode *)strnode;
    int svprovisional = itypeBoundProvisional;
    StaticBorrow svhow = itypeStaticHow;
    itypeStaticHow = StaticOff;
    int bound = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&type->fields, cnt, nodesp)) {
        if (itypeThreadBoundAt(((IExpNode *)*nodesp)->vtype)) {
            bound = 1;
            break;
        }
    }
    if (!bound && type->derived) {
        for (nodesFor(type->derived, cnt, nodesp)) {
            if (itypeThreadBoundAt(*nodesp)) {
                bound = 1;
                break;
            }
        }
    }
    itypeBoundProvisional = svprovisional;
    itypeStaticHow = svhow;
    return bound;
}

// Append to 'buf' a type as the thread check's message spells it: a reference
// or an array as it is written ('&mut Point', 'Rc[imm, Point]', '*u64',
// 'Array[u8, 4]'), a borrow's permission always spelled out and an owner's left
// out when it is the default ('Uni[Point]'), anything else by its name
void itypeSpellCat(char *buf, size_t size, INode *type, int depth) {
    size_t used = strlen(buf);
    if (!isTypeNode(type)) {
        snprintf(buf + used, size - used, "?");
        return;
    }
    INode *dcl = itypeGetTypeDcl(type);
    if (depth < 4 && (dcl->tag == RefTag || dcl->tag == ArrayRefTag || dcl->tag == VirtRefTag)) {
        RefNode *ref = (RefNode *)dcl;
        INode *perm = ref->perm && isTypeNode(ref->perm) ? itypeGetTypeDcl(ref->perm) : NULL;
        Name *permname = perm ? inodeGetName(perm) : NULL;
        char *pname = permname ? &permname->namestr : "?";
        INode *region = ref->region && isTypeNode(ref->region) ? itypeGetTypeDcl(ref->region) : ref->region;
        char *shape = dcl->tag == VirtRefTag ? "<" : "";
        Name *regname = region && region->tag == StructTag ? ((StructNode *)region)->namesym : NULL;
        char *rname = regname ? &regname->namestr : "?";
        if (region == borrowRef) {
            // A slice is the borrow of the body of a run-time length: '&ro Array[T]'
            if (dcl->tag == ArrayRefTag) {
                snprintf(buf + used, size - used, "&%s Array[", pname);
                itypeSpellCat(buf, size, ref->vtexp, depth + 1);
                used = strlen(buf);
                snprintf(buf + used, size - used, "]");
                return;
            }
            // A virtual reference as it is written, '&<fn(i32) i32' or '&<mut Shape'
            if (dcl->tag == VirtRefTag)
                snprintf(buf + used, size - used, "&<%s%s", strcmp(pname, "ro") == 0 ? "" : pname,
                    strcmp(pname, "ro") == 0 ? "" : " ");
            else
                snprintf(buf + used, size - used, "&%s %s", pname, shape);
            itypeSpellCat(buf, size, ref->vtexp, depth + 1);
            refMarksCat(buf, size, ref->marks);
            return;
        }
        // A managed reference: 'Rc[mut, Point]', whether thin or virtual, its
        // permission left out where it is the one an owner takes unwritten: 'Rc[Point]'
        if (refOwnerPermIsDefault(ref))
            snprintf(buf + used, size - used, "%s[", rname);
        else
            snprintf(buf + used, size - used, "%s[%s, ", rname, pname);
        itypeSpellCat(buf, size, ref->vtexp, depth + 1);
        refMarksCat(buf, size, ref->marks);
        used = strlen(buf);
        snprintf(buf + used, size - used, "]");
        return;
    }
    if (depth < 4 && dcl->tag == PtrTag) {
        snprintf(buf + used, size - used, "*");
        itypeSpellCat(buf, size, ((StarNode *)dcl)->vtexp, depth + 1);
        return;
    }
    // An array as it is written, 'Array[u8, 4]', a nested one with its sizes
    // together, outermost first: 'Array[f32, 2, 3]'
    if (depth < 4 && dcl->tag == ArrayTag) {
        // An array type written with other than one literal size and one element type is refused
        // where it is checked (arrayTypeCheck) but is still named by what follows, so what is
        // wrong with it is not read here
        INode *elem = dcl;
        while (elem != NULL && elem->tag == ArrayTag) {
            ArrayNode *arr = (ArrayNode*)elem;
            if (arr->dimens == NULL || arr->dimens->used != 1 || nodesGet(arr->dimens, 0)->tag != ULitTag
                || arr->elems == NULL || arr->elems->used != 1) {
                elem = NULL;
                break;
            }
            elem = arrayElemType(elem);
        }
        if (elem == NULL) {
            snprintf(buf + used, size - used, "Array[?]");
            return;
        }
        snprintf(buf + used, size - used, "Array[");
        itypeSpellCat(buf, size, elem, depth + 1);
        for (INode *dim = dcl; dim != elem; dim = arrayElemType(dim)) {
            used = strlen(buf);
            snprintf(buf + used, size - used, ", %llu", (unsigned long long)arrayDim1(dim));
        }
        used = strlen(buf);
        snprintf(buf + used, size - used, "]");
        return;
    }
    // A callable trait, the type a signature behind a virtual reference stands
    // for, is spelled as the signature was written
    if (dcl->tag == StructTag && ((StructNode *)dcl)->callsig != NULL) {
        char sig[300] = "";
        genericFnSigCat(sig, sizeof(sig), ((StructNode *)dcl)->callsig);
        snprintf(buf + used, size - used, "%s", sig);
        return;
    }
    // 'void' is a type argument as any other ('Result[void, E]') and names itself
    if (dcl->tag == VoidTag) {
        snprintf(buf + used, size - used, "void");
        return;
    }
    snprintf(buf + used, size - used, "%s", itypeName(dcl));
}

#define ThreadBoundPathMax 16
#define ThreadBoundPathSize 256

// The culprit walk: the first thread-bound part of 'type', following only
// what itypeThreadBound says is bound, and never into a struct it has passed
// through already, so a cycle whose cause lies off it is left for the cause
static INode *itypeThreadBoundCulprit(INode *type, char *path, size_t size,
        StructNode **seen, uint32_t nseen) {
    if (type == NULL || nseen >= ThreadBoundPathMax)
        return NULL;
    size_t used = strlen(path);
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? itypeThreadBoundCulprit(itypeGetTypeDcl(type), path, size, seen, nseen) : NULL;
    case AliasDclTag:
        return itypeThreadBoundCulprit(((AliasDclNode *)type)->target, path, size, seen, nseen);
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        switch (itypeRefBinds((RefNode *)type)) {
        case RefCrossesAll:
            return NULL;
        case RefCrosses:
            // A borrow of the whole program that crosses leaves its target
            // to blame: a struct names itself and its field, anything else
            // is named as what the borrow points at
            if (path[0] == '\0' && refThreadBinds((RefNode *)type) == RefBindsBorrow
                && isTypeNode(((RefNode *)type)->vtexp)
                && itypeGetTypeDcl(((RefNode *)type)->vtexp)->tag != StructTag)
                snprintf(path, size, "what the borrow points at");
            if (type->tag == VirtRefTag && (((RefNode *)type)->marks & RefMarkSendable))
                return NULL;
            return itypeThreadBoundCulprit(((RefNode *)type)->vtexp, path, size, seen, nseen);
        default:
            return type;
        }
    case PtrTag:
        return type;
    case ArrayTag:
        snprintf(path + used, size - used, used ? "[]" : "an element");
        return itypeThreadBoundCulprit(arrayElemType(type), path, size, seen, nseen);
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        uint32_t index = 0;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (itypeThreadBoundHow(*nodesp, NULL, itypeStaticHow)) {
                snprintf(path + used, size - used, used ? ".%u" : "element %u", index);
                return itypeThreadBoundCulprit(*nodesp, path, size, seen, nseen);
            }
            ++index;
        }
        return NULL;
    }
    case StructTag: {
        StructNode *strnode = (StructNode *)type;
        for (uint32_t i = 0; i < nseen; ++i) {
            if (seen[i] == strnode)
                return NULL;
        }
        seen[nseen++] = strnode;
        if (itypeIsOpenTrait(strnode) && !structDeclaresTrait(strnode, sendableTrait))
            return type;
        INode **nodesp;
        uint32_t cnt;
        // What was said so far, restored where a type argument or a variant,
        // each named afresh, turns out not to hold the culprit
        char saved[ThreadBoundPathSize];
        snprintf(saved, sizeof(saved), "%s", path);
        // Declared Sendable, and bound only by a type argument
        if (structDeclaresTrait(strnode, sendableTrait)) {
            Nodes *args = itypeInstanceTypeArgs(type);
            if (args == NULL || actorIsMessage(type))
                return NULL;
            for (nodesFor(args, cnt, nodesp)) {
                if (!itypeThreadBoundHow(*nodesp, NULL, itypeStaticHow))
                    continue;
                path[0] = '\0';
                INode *culprit = itypeThreadBoundCulprit(*nodesp, path, size, seen, nseen);
                if (culprit) {
                    if (path[0] == '\0')
                        snprintf(path, size, "its type argument");
                    return culprit;
                }
                snprintf(path, size, "%s", saved);
            }
            return NULL;
        }
        if (path[0] == '\0') {
            itypeSpellCat(path, size, type, 0);
            used = strlen(path);
        }
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            FieldDclNode *field = (FieldDclNode *)*nodesp;
            if (!itypeThreadBoundHow(field->vtype, NULL, itypeStaticHow))
                continue;
            // (what a variant declared as a type holds has no name to give)
            if (field->namesym != payloadName)
                snprintf(path + used, size - used, ".%s", &field->namesym->namestr);
            INode *culprit = itypeThreadBoundCulprit(field->vtype, path, size, seen, nseen);
            if (culprit)
                return culprit;
            path[used] = '\0';
        }
        // What a generator's frame keeps, named by the local that holds it
        GenInfo *gen = yieldAny() ? yieldGenOfStruct((INode *)strnode) : NULL;
        Nodes *kept = gen ? yieldFrameVars(gen) : NULL;
        if (kept) {
            for (nodesFor(kept, cnt, nodesp)) {
                VarDclNode *var = (VarDclNode *)*nodesp;
                if (!itypeThreadBoundHow(var->vtype, NULL, itypeStaticHow))
                    continue;
                snprintf(path + used, size - used, "'s local '%s' (kept across a 'yield')", &var->namesym->namestr);
                INode *culprit = itypeThreadBoundCulprit(var->vtype, path, size, seen, nseen);
                if (culprit)
                    return culprit;
                path[used] = '\0';
            }
        }
        // An enum's variant is named by itself
        if (strnode->derived) {
            for (nodesFor(strnode->derived, cnt, nodesp)) {
                if (!itypeThreadBoundHow(*nodesp, NULL, itypeStaticHow))
                    continue;
                path[0] = '\0';
                INode *culprit = itypeThreadBoundCulprit(*nodesp, path, size, seen, nseen);
                if (culprit)
                    return culprit;
                snprintf(path, size, "%s", saved);
            }
        }
        return NULL;
    }
    default:
        return NULL;
    }
}

INode *itypeThreadBoundWhyHow(INode *type, char *path, size_t size, StaticBorrow how) {
    StructNode *seen[ThreadBoundPathMax];
    StaticBorrow svhow = itypeStaticHow;
    itypeStaticHow = how;
    path[0] = '\0';
    INode *culprit = itypeThreadBoundCulprit(type, path, size, seen, 0);
    itypeStaticHow = svhow;
    return culprit;
}

INode *itypeThreadBoundWhy(INode *type, char *path, size_t size) {
    return itypeThreadBoundWhyHow(type, path, size, StaticOff);
}

// ---- The share check: may a borrow of this type be held by several threads at once? ----
//
// Sendable says a value may be handed to another thread; Shareable says a
// borrow of it may be held by several at once (Rust's Sync), so each reads it
// while the others do: the passes of a 'parallel each' naming a value from
// outside, the threads of an 'Arc'. Granted from the type's contents, never by
// names. A type is not Shareable when it holds, in a field, a variant, a
// tuple's or array's element, behind a borrow or an owner, or as the argument
// of a generic instance:
//   - an owner that may be aliased in a region not declaring ThreadSafe (an
//     Rc), or a traced reference (a Gc): a copy made by two threads together
//     writes a count or a collector root that nothing makes atomic;
//   - a reference that writes through a shared path (refWritesShared: '&mut',
//     'mut1', 'Arc[mut, T]'): Cone's '&mut' is shared mutable, so what holds
//     one writes through a '&' of it. A borrow of the item a pass is lent is
//     the pass's own, so the caller asks without this rule (mutrule 0).
// A struct declaring Shareable is taken at its word, except that an instance
// of a generic one is Shareable only where its type arguments are. Raw
// pointers of a type that is not generic are trusted (nothing is followed
// behind one), and an Arc, an atomic and a number are free. A virtual
// reference (to a trait or a callable) is NOT Shareable unless it says so: its
// implementers are not known, so the reference marks the value it points at,
// '&<Shape + Shareable' (or '+ Sendable'), and is held to it where it is made.

// The structs a walk of a type has been into (ItypeSeen, itype.h)
void itypeSeenInit(ItypeSeen *seen) {
    seen->types = seen->first;
    seen->cnt = 0;
    seen->max = sizeof(seen->first) / sizeof(seen->first[0]);
}

int itypeSeenAdd(ItypeSeen *seen, INode *type) {
    for (uint32_t i = 0; i < seen->cnt; ++i) {
        if (seen->types[i] == type)
            return 0;
    }
    if (seen->cnt == seen->max) {
        INode **grown = (INode **)malloc(seen->max * 2 * sizeof(INode *));
        if (grown == NULL)
            errorExit(ExitMem, "Error: Out of memory");
        memcpy(grown, seen->types, seen->cnt * sizeof(INode *));
        if (seen->types != seen->first)
            free(seen->types);
        seen->types = grown;
        seen->max *= 2;
    }
    seen->types[seen->cnt++] = type;
    return 1;
}

void itypeSeenFree(ItypeSeen *seen) {
    if (seen->types != seen->first)
        free(seen->types);
}

// The first reference in 'type' that makes it not Shareable, or NULL; 'path'
// says where it sits ('Job.data'), as the thread check's does
static INode *itypeShareCulprit(INode *type, int mutrule, ItypeSeen *seen, char *path, size_t size) {
    if (type == NULL)
        return NULL;
    size_t used = strlen(path);
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? itypeShareCulprit(itypeGetTypeDcl(type), mutrule, seen,path, size) : NULL;
    case AliasDclTag:
        return itypeShareCulprit(((AliasDclNode *)type)->target, mutrule, seen,path, size);
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        if (refCountsPlain((RefNode *)type) || (mutrule && refWritesShared((RefNode *)type)))
            return type;
        // A reference to a trait or a callable hides the implementer, so nothing
        // says a borrow of it may be shared (Rust's &dyn Trait is not Sync): the
        // reference vouches for it, '+ Shareable' (or '+ Sendable', which is
        // Shareable too)
        if (type->tag == VirtRefTag) {
            if (((RefNode *)type)->marks & (RefMarkShareable | RefMarkSendable))
                return NULL;
            return type;
        }
        return itypeShareCulprit(((RefNode *)type)->vtexp, mutrule, seen,path, size);
    case ArrayTag:
        snprintf(path + used, size - used, used ? "[]" : "an element");
        {
            INode *culprit = itypeShareCulprit(arrayElemType(type), mutrule, seen,path, size);
            if (culprit == NULL)
                path[used] = '\0';
            return culprit;
        }
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        uint32_t index = 0;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            snprintf(path + used, size - used, used ? ".%u" : "element %u", index++);
            INode *culprit = itypeShareCulprit(*nodesp, mutrule, seen,path, size);
            if (culprit)
                return culprit;
            path[used] = '\0';
        }
        return NULL;
    }
    case StructTag: {
        if (!itypeSeenAdd(seen, type))
            return NULL;        // (found where it was first asked)
        StructNode *strnode = (StructNode *)type;
        INode **nodesp;
        uint32_t cnt;
        if (used == 0)
            itypeSpellCat(path, size, type, 0);
        size_t named = strlen(path);
        // An instance of a generic type is shareable only if every type
        // argument is (Rust's rule: Vec<T> is Sync iff T is), whatever raw
        // pointer it keeps its items behind
        Nodes *args = itypeInstanceTypeArgs(type);
        if (args != NULL) {
            for (nodesFor(args, cnt, nodesp)) {
                char argpath[8] = "";
                INode *culprit = itypeShareCulprit(*nodesp, mutrule, seen,argpath, sizeof(argpath));
                if (culprit) {
                    snprintf(path + named, size - named, "'s type argument");
                    return culprit;
                }
            }
        }
        if (structDeclaresTrait(strnode, shareableTrait))
            return NULL;
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            FieldDclNode *field = (FieldDclNode *)*nodesp;
            if (field->namesym != payloadName)
                snprintf(path + named, size - named, ".%s", &field->namesym->namestr);
            INode *culprit = itypeShareCulprit(field->vtype, mutrule, seen,path, size);
            if (culprit)
                return culprit;
            path[named] = '\0';
        }
        // An enum holds whichever of its variants the value is
        if (strnode->derived) {
            for (nodesFor(strnode->derived, cnt, nodesp)) {
                path[used] = '\0';
                INode *culprit = itypeShareCulprit(*nodesp, mutrule, seen,path, size);
                if (culprit)
                    return culprit;
                path[named] = '\0';
            }
        }
        path[used] = '\0';
        return NULL;
    }
    default:
        return NULL;
    }
}

INode *itypeNotShareableWhy(INode *type, int mutrule, char *path, size_t size) {
    ItypeSeen seen;
    itypeSeenInit(&seen);
    path[0] = '\0';
    INode *culprit = itypeShareCulprit(type, mutrule, &seen, path, size);
    itypeSeenFree(&seen);
    return culprit;
}

int itypeNotShareable(INode *type) {
    char path[256];
    return itypeNotShareableWhy(type, 1, path, sizeof(path)) != NULL;
}

// Do a struct's own fields, or an enum's variants, make it not Shareable, as
// they would if it did not declare Shareable? (--report-trust's question of a
// declared Shareable: see itypeFieldsThreadBound)
int itypeFieldsNotShareable(INode *strnode) {
    StructNode *type = (StructNode *)strnode;
    ItypeSeen seen;
    itypeSeenInit(&seen);
    char path[256];
    int not = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&type->fields, cnt, nodesp)) {
        path[0] = '\0';
        if (itypeShareCulprit(((FieldDclNode *)*nodesp)->vtype, 1, &seen, path, sizeof(path))) {
            not = 1;
            break;
        }
    }
    if (!not && type->derived) {
        for (nodesFor(type->derived, cnt, nodesp)) {
            path[0] = '\0';
            if (itypeShareCulprit(*nodesp, 1, &seen, path, sizeof(path))) {
                not = 1;
                break;
            }
        }
    }
    itypeSeenFree(&seen);
    return not;
}

// Set when an answer reached a struct not yet type checked, whose fields may
// not all be known: a "no" that depended on it is not remembered. Shared by
// the walks for a traced reference, for what cannot be traced and for an atomic
// value.
static int itypeTracedProvisional = 0;

// The structs being asked, by their memo, innermost last; and the lowest depth
// at which one of them was reached again while the question was open
enum { itypeAskMax = 64, itypeAskNone = 1 << 30 };
static uint8_t *itypeAskStack[itypeAskMax];
static int itypeAskDepth = 0;
static int itypeAskLow = itypeAskNone;

// What an itypeStructHolds walk asks, beyond the fields: an atomic value asks
// of the fields alone; the traced questions ask of what a GcTraceElements type's
// gcTraceElements gives references to too, and 'cannot trace' passes over the raw
// pointers its gcTraceElements covers
enum HoldsAsk {
    HoldsAskFields,
    HoldsAskElements,
    HoldsAskElementsCovered
};

// Does a value of this struct hold what 'holdsfn' looks for, in a field or,
// for an enum or a closed trait, in a variant? Remembered in *memo
// (HoldsTraced*) once the struct is type checked.
static int itypeStructHolds(StructNode *type, uint8_t *memo, int (*holdsfn)(INode *), int ask) {
    switch (*memo) {
    case HoldsTracedYes:
        return 1;
    case HoldsTracedNo:
        return 0;
    case HoldsTracedAsking: {
        // A struct reaches itself again through a reference or its gcTraceElements
        // ('next Rc[Node]'); what it holds is found where it was first
        // asked, and the answers that waited on it are settled there
        int at = itypeAskDepth < itypeAskMax ? itypeAskDepth : itypeAskMax;
        while (--at >= 0 && itypeAskStack[at] != memo)
            ;
        if (at < 0)
            itypeTracedProvisional = 1;
        else if (at < itypeAskLow)
            itypeAskLow = at;
        return 0;
    }
    default:
        break;
    }
    int svprovisional = itypeTracedProvisional;
    itypeTracedProvisional = 0;
    int svlow = itypeAskLow;
    itypeAskLow = itypeAskNone;
    int mydepth = itypeAskDepth++;
    if (mydepth < itypeAskMax)
        itypeAskStack[mydepth] = memo;
    *memo = HoldsTracedAsking;

    int holds = 0;
    INode **nodesp;
    uint32_t cnt;
    // What the type's gcTraceElements gives references to is held too; a malformed one
    // is reported where it is declared and covers nothing
    INode *traceelem = ask != HoldsAskFields ? structGcTraceElementsElem(type) : NULL;
    for (nodelistFor(&type->fields, cnt, nodesp)) {
        INode *ftype = ((IExpNode *)*nodesp)->vtype;
        // A raw pointer the type's own gcTraceElements covers is not a hole in its trace
        if (ask == HoldsAskElementsCovered && traceelem && ftype && itypeGetTypeDcl(ftype)->tag == PtrTag)
            continue;
        if (holdsfn(ftype)) {
            holds = 1;
            break;
        }
    }
    // An enum or a closed trait holds whichever of its variants the value is
    if (!holds && type->derived) {
        for (nodesFor(type->derived, cnt, nodesp)) {
            if (holdsfn(*nodesp)) {
                holds = 1;
                break;
            }
        }
    }
    if (!holds && traceelem && holdsfn(traceelem))
        holds = 1;
    if (ask != HoldsAskFields && structGcTraceElementsPending(type))
        itypeTracedProvisional = 1;

    if (!(type->flags & TypeChecked))
        itypeTracedProvisional = 1;
    --itypeAskDepth;
    // A "no" that waited on a struct still being asked above this one is not
    // final until that one is
    int waits = itypeAskLow < mydepth;
    if (holds && (type->flags & TypeChecked))
        *memo = HoldsTracedYes;
    else if (!holds && !itypeTracedProvisional && !waits)
        *memo = HoldsTracedNo;
    else
        *memo = HoldsTracedUnknown;
    itypeAskLow = waits && itypeAskLow < svlow ? itypeAskLow : svlow;
    itypeTracedProvisional |= svprovisional;
    return holds;
}

static int itypeStructHoldsTraced(StructNode *type) {
    return itypeStructHolds(type, &type->holdstraced, itypeHoldsTraced, HoldsAskElements);
}

// Does a value of this type hold an atomic value where it sits: is it a struct
// declaring 'AtomicValue', or a tuple, array, struct or enum holding one
// inline? The walk stops at every reference and pointer: a value holding the
// address of an atomic holds no atomic itself. Asked of a global, whose
// storage may not be read-only when it does, and of a 'const', which may not
// hold one; a struct's answer is remembered once it is checked.
int itypeHoldsAtomic(INode *type) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? itypeHoldsAtomic(itypeGetTypeDcl(type)) : 0;
    case AliasDclTag:
        return itypeHoldsAtomic(((AliasDclNode *)type)->target);
    case ArrayTag:
        return itypeHoldsAtomic(arrayElemType(type));
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (itypeHoldsAtomic(*nodesp))
                return 1;
        }
        return 0;
    }
    case StructTag: {
        StructNode *strnode = (StructNode *)type;
        if (structDeclaresTrait(strnode, atomicValueTrait))
            return 1;
        return itypeStructHolds(strnode, &strnode->holdsatomic, itypeHoldsAtomic, HoldsAskFields);
    }
    default:
        return 0;
    }
}

// May a callee holding only a read-only borrow of a value of this type still
// change it (so store a borrow in it)? Conservative: yes for an atomic, a lock
// (a struct declaring 'LockPermission', or a reference whose permission is a
// lock), a writable reference found anywhere inside (a shared path writing
// through '&mut'), a raw pointer, an arena, a virtual reference, and any type
// not seen all of (a type parameter, a trait, a closure); no only for numbers,
// and arrays, tuples, structs and references made wholly of types answering no.
// Not remembered; past 8 levels it answers yes.
int itypeMayMutateShared(INode *type, int most) {
    if (type == NULL || most <= 0)
        return 1;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? itypeMayMutateShared(itypeGetTypeDcl(type), most) : 1;
    case AliasDclTag:
        return itypeMayMutateShared(((AliasDclNode *)type)->target, most);
    case IntNbrTag:
    case UintNbrTag:
    case FloatNbrTag:
    case EnumTag:
        return 0;
    case RefTag:
    case ArrayRefTag:
    {
        RefNode *ref = (RefNode *)type;
        if (permIsLock(ref->perm) || (permGetFlags(ref->perm) & MayWrite))
            return 1;
        return itypeMayMutateShared(ref->vtexp, most - 1);
    }
    case PtrTag:
        // The raw pointer a container keeps its block by ('List', 'Dict'): what
        // it points at is judged as a reference to it would be
        return itypeMayMutateShared(((StarNode *)type)->vtexp, most - 1);
    case ArrayTag:
        return itypeMayMutateShared(arrayElemType(type), most - 1);
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (itypeMayMutateShared(*nodesp, most - 1))
                return 1;
        }
        return 0;
    }
    case StructTag: {
        StructNode *strnode = (StructNode *)type;
        if (structDeclaresTrait(strnode, atomicValueTrait) || structDeclaresTrait(strnode, lockPermTrait)
                || strnode->lends == LendsNoLoanMut)
            return 1;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            if (itypeMayMutateShared(((IExpNode *)*nodesp)->vtype, most - 1))
                return 1;
        }
        return 0;
    }
    default:
        return 1;
    }
}

// An owning reference into a region that is not traced ('Rc', 'Uni', any
// counted region): a trace passes through it to the value it holds. The type a
// thin one points at, or the element of the array body a fat one does; NULL
// where a trace could find nothing there (text, a borrow, a virtual reference,
// whose value's type it does not know).
static INode *itypeBehindOwner(RefNode *ref) {
    if (ref->tag == VirtRefTag || !regionIsRegionRef(ref->region) || regionIsTraced(ref->region))
        return NULL;
    if (refIsFat(ref))
        return itypeIsArrayBody(ref->vtexp) ? itypeLenBodyElem(ref->vtexp) : NULL;
    return ref->vtexp;
}

static int itypeStructHoldsBarriered(StructNode *type);

// Does a value of this type hold a reference into a traced region declaring
// 'writeBarrier', as itypeHoldsTraced finds a traced one? What a store of the
// value must tell that region's collector of.
int itypeHoldsBarriered(INode *type) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? itypeHoldsBarriered(itypeGetTypeDcl(type)) : 0;
    case AliasDclTag:
        return itypeHoldsBarriered(((AliasDclNode *)type)->target);
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag: {
        RefNode *ref = (RefNode *)type;
        if (regionIsTraced(ref->region))
            return regionHasBarrier(ref->region);
        INode *behind = itypeBehindOwner(ref);
        return behind != NULL && itypeHoldsBarriered(behind);
    }
    case ArrayTag:
        return itypeHoldsBarriered(arrayElemType(type));
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (itypeHoldsBarriered(*nodesp))
                return 1;
        }
        return 0;
    }
    case StructTag:
        return itypeStructHoldsBarriered((StructNode *)type);
    default:
        return 0;
    }
}

static int itypeStructHoldsBarriered(StructNode *type) {
    return itypeStructHolds(type, &type->holdsbarrier, itypeHoldsBarriered, HoldsAskElements);
}

static int itypeStructCannotTrace(StructNode *type);

// Can a trace not reach everything a value of this type holds that it must?
// Asked of a type that holds a traced reference (itypeHoldsTraced): a raw
// pointer to a value that may hold one is a place a trace cannot follow, unless
// the type that holds the pointer declares GcTraceElements, giving a reference to what
// it points at; an owning reference of a region that cannot be passed through
// (itypeBehindOwner, regionCanPassTrace), or of an array body, is another.
// Infectious: a type holding such a part cannot be traced either. A pointer to
// bytes, or to numbers, is not one: it cannot lead to a traced reference.
int itypeCannotTrace(INode *type) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? itypeCannotTrace(itypeGetTypeDcl(type)) : 0;
    case AliasDclTag:
        return itypeCannotTrace(((AliasDclNode *)type)->target);
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag: {
        RefNode *ref = (RefNode *)type;
        if (ref->tag == VirtRefTag || !regionIsRegionRef(ref->region) || regionIsTraced(ref->region))
            return 0;
        INode *behind = itypeBehindOwner(ref);
        if (behind == NULL || !itypeHoldsTraced(behind))
            return 0;
        // The elements of an array body are walked by the count the owner carries
        // (genlTraceThrough), for a trace and for a write barrier alike: a store of
        // the whole owner hands the barrier each element, as a store into the body
        // does. A collector that marks while the program runs must hear of each store
        // of a reference to a value holding a traced reference, and can hear of the
        // traced reference only: a value behind any other owner is not walked then,
        // so such an owner is refused.
        int arrayowner = refIsFat(ref) && itypeIsArrayBody(ref->vtexp);
        if (!regionCanPassTrace(ref->region) || (!arrayowner && itypeHoldsBarriered(behind)))
            return 1;
        return itypeCannotTrace(behind);
    }
    case PtrTag:
        return itypeHoldsTraced(((StarNode *)type)->vtexp);
    case ArrayTag:
        return itypeCannotTrace(arrayElemType(type));
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (itypeCannotTrace(*nodesp))
                return 1;
        }
        return 0;
    }
    case StructTag:
        return itypeStructCannotTrace((StructNode *)type);
    default:
        return 0;
    }
}

static int itypeStructCannotTrace(StructNode *type) {
    return itypeStructHolds(type, &type->cannottrace, itypeCannotTrace, HoldsAskElementsCovered);
}

// Does a value of this type hold a traced reference where it sits: is it a
// reference into a region declaring 'Traced', or an owning reference of any
// other region to a value that does (a trace passes through 'Rc' and 'Uni'), or
// a tuple, array, struct or enum holding one inline, or a type declaring GcTraceElements
// whose gcTraceElements gives references to values that do? The walk stops at
// borrows and at raw pointers, which a type covers by declaring it (itypeCannotTrace).
// A struct's answer is remembered once it is checked, since the trace, the type
// record, the rules, and later rooting and barriers, all ask it.
int itypeHoldsTraced(INode *type) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? itypeHoldsTraced(itypeGetTypeDcl(type)) : 0;
    case AliasDclTag:
        return itypeHoldsTraced(((AliasDclNode *)type)->target);
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag: {
        RefNode *ref = (RefNode *)type;
        if (regionIsTraced(ref->region))
            return 1;
        INode *behind = itypeBehindOwner(ref);
        return behind != NULL && itypeHoldsTraced(behind);
    }
    case ArrayTag:
        return itypeHoldsTraced(arrayElemType(type));
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (itypeHoldsTraced(*nodesp))
                return 1;
        }
        return 0;
    }
    case StructTag:
        // Core's Erased is a value known only by its type record, which may
        // hold anything: it needs tracing wherever anything is traced
        if (coreIsErased(type))
            return regionTracedAnywhere();
        return itypeStructHoldsTraced((StructNode *)type);
    default:
        return 0;
    }
}

// itypeHoldsTraced's walk, in three other senses. Collected: looking for a
// reference into a traced region that is not actor-local. Rooted: the same, and
// an Erased value holds one wherever such a region is declared. Placed: looking for
// any traced reference, but passing over an actor's state, which the actors
// runtime hands to the actor's collector between messages wherever it keeps it
// (an Arc's block, raw memory): a traced reference held there is found. The
// answer is not remembered; a struct reached again within one walk is passed over.
typedef enum {
    HoldsWalkCollected,
    HoldsWalkPlaced,
    HoldsWalkRooted
} HoldsWalk;

static int itypeHoldsWalkAt(INode *type, HoldsWalk walk, ItypeSeen *seen) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? itypeHoldsWalkAt(itypeGetTypeDcl(type), walk, seen) : 0;
    case AliasDclTag:
        return itypeHoldsWalkAt(((AliasDclNode *)type)->target, walk, seen);
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag: {
        RefNode *ref = (RefNode *)type;
        if (regionIsTraced(ref->region))
            return walk == HoldsWalkPlaced || !regionIsActorLocal(ref->region);
        INode *behind = itypeBehindOwner(ref);
        return behind != NULL && itypeHoldsWalkAt(behind, walk, seen);
    }
    case ArrayTag:
        return itypeHoldsWalkAt(arrayElemType(type), walk, seen);
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (itypeHoldsWalkAt(*nodesp, walk, seen))
                return 1;
        }
        return 0;
    }
    case StructTag: {
        // Core's Erased may hold anything, a collected reference too, wherever
        // one is declared (as itypeHoldsTraced finds, for any traced one): so a
        // stack's roots must have it, where the refusal of a collected reference
        // in an actor (itypeHoldsCollected) must not, or an actor's state holding
        // one (the actors package's Pending) would be refused beside any Gc
        if (walk == HoldsWalkRooted && coreIsErased(type))
            return regionCollectedAnywhere();
        if (!itypeSeenAdd(seen, type))
            return 0;
        StructNode *strnode = (StructNode *)type;
        if (walk == HoldsWalkPlaced && actorIsState(type))
            return 0;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            if (itypeHoldsWalkAt(((IExpNode *)*nodesp)->vtype, walk, seen))
                return 1;
        }
        if (strnode->derived) {
            for (nodesFor(strnode->derived, cnt, nodesp)) {
                if (itypeHoldsWalkAt(*nodesp, walk, seen))
                    return 1;
            }
        }
        INode *elem = structGcTraceElementsElem(strnode);
        return elem != NULL && itypeHoldsWalkAt(elem, walk, seen);
    }
    default:
        return 0;
    }
}

// One walk of 'type', in the sense 'walk' names
static int itypeHoldsWalk(INode *type, HoldsWalk walk) {
    ItypeSeen seen;
    itypeSeenInit(&seen);
    int holds = itypeHoldsWalkAt(type, walk, &seen);
    itypeSeenFree(&seen);
    return holds;
}

// Is there an owner in what a value of this type is made of or reaches: a
// reference into a region, whatever its permission, in a field, variant,
// element or tuple part, or behind a reference or a pointer (a collection keeps
// its elements behind one)? Core's Erased may hold anything, so it does.
static int itypeHoldsOwnerAt(INode *type, ItypeSeen *seen) {
    if (type == NULL)
        return 0;
    INode **nodesp;
    uint32_t cnt;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? itypeHoldsOwnerAt(itypeGetTypeDcl(type), seen) : 0;
    case AliasDclTag:
        return itypeHoldsOwnerAt(((AliasDclNode *)type)->target, seen);
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag: {
        RefNode *ref = (RefNode *)type;
        if (itypeGetTypeDcl(ref->region) != borrowRef)
            return 1;
        return itypeHoldsOwnerAt(ref->vtexp, seen);
    }
    case PtrTag:
        return itypeHoldsOwnerAt(((StarNode *)type)->vtexp, seen);
    case ArrayTag:
        return itypeHoldsOwnerAt(arrayElemType(type), seen);
    case TTupleTag:
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (itypeHoldsOwnerAt(*nodesp, seen))
                return 1;
        }
        return 0;
    case StructTag: {
        if (coreIsErased(type))
            return 1;
        if (!itypeSeenAdd(seen, type))
            return 0;
        StructNode *strnode = (StructNode *)type;
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            if (itypeHoldsOwnerAt(((IExpNode *)*nodesp)->vtype, seen))
                return 1;
        }
        // An enum or a closed trait holds whichever of its variants the value is
        if (strnode->derived) {
            for (nodesFor(strnode->derived, cnt, nodesp)) {
                if (itypeHoldsOwnerAt(*nodesp, seen))
                    return 1;
            }
        }
        INode *elem = structGcTraceElementsElem(strnode);
        return elem != NULL && itypeHoldsOwnerAt(elem, seen);
    }
    default:
        return 0;
    }
}

int itypeHoldsOwner(INode *type) {
    ItypeSeen seen;
    itypeSeenInit(&seen);
    int holds = itypeHoldsOwnerAt(type, &seen);
    itypeSeenFree(&seen);
    return holds;
}

int itypeHoldsCollected(INode *type) {
    return itypeHoldsWalk(type, HoldsWalkCollected);
}

// Does a value of this type need a slot in a function's root frame: does it hold
// a traced reference (itypeHoldsTraced) that a stack's roots must find, a
// collected one, as itypeHoldsCollected finds (and an Erased value, wherever one
// is declared)? An actor-local reference is found from the actor's state and its
// parked records, never from a stack.
int itypeHoldsRooted(INode *type) {
    if (!itypeHoldsTraced(type))
        return 0;
    return itypeHoldsWalk(type, HoldsWalkRooted);
}

int itypeHoldsTracedPlaced(INode *type) {
    return itypeHoldsWalk(type, HoldsWalkPlaced);
}

// Does a value of this type hold a borrowed reference where it sits, other
// than a reference to a function (which points at code, not at anything that
// dies)? Like itypeHoldsTraced, the walk stops at owning references and
// pointers. Asked only of what a traced region allocates.
int itypeHoldsBorrow(INode *type) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? itypeHoldsBorrow(itypeGetTypeDcl(type)) : 0;
    case AliasDclTag:
        return itypeHoldsBorrow(((AliasDclNode *)type)->target);
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        return itypeGetTypeDcl(((RefNode *)type)->region) == borrowRef
            && itypeGetTypeDcl(((RefNode *)type)->vtexp)->tag != FnSigTag;
    case ArrayTag:
        return itypeHoldsBorrow(arrayElemType(type));
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (itypeHoldsBorrow(*nodesp))
                return 1;
        }
        return 0;
    }
    case StructTag: {
        StructNode *strnode = (StructNode *)type;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            if (itypeHoldsBorrow(((IExpNode *)*nodesp)->vtype))
                return 1;
        }
        if (strnode->derived) {
            for (nodesFor(strnode->derived, cnt, nodesp)) {
                if (itypeHoldsBorrow(*nodesp))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

// Look for named field/method in type
INode *iTypeFindFnField(INode *type, Name *name) {
    switch (type->tag) {
    case StructTag:
    case UintNbrTag:
    case IntNbrTag:
    case FloatNbrTag:
        return iNsTypeFindFnField((INsTypeNode*)type, name);
    case PtrTag:
        return iNsTypeFindFnField(ptrType, name);
    default:
        return NULL;
    }
}

// Refuse a name that names a generic type bare -- 'Box' for a 'struct Box[T]' --
// and return 1 if it is one. A generic is a template, not a type: only its
// instances are types, so a name that stops at the generic names no type at all.
// A folded name answers for what it folds; an 'alias' statement does not,
// because its own target is checked, and refused, where the statement is.
int itypeRefuseBareGeneric(INode *type) {
    if (!isNameUseNode(type))
        return 0;
    INode *dcl = ((NameUseNode*)type)->dclnode;
    // A generic alias is a type only with its arguments, 'Items[i64]'
    AliasDclNode *alias = aliasDclGeneric(dcl);
    if (alias) {
        uint32_t expected = alias->genericinfo->parms->used;
        errorMsgNode(type, ErrorArgCount, "The alias %s takes %u type argument%s, and this gives 0.",
            &alias->namesym->namestr, expected, expected == 1 ? "" : "s");
        ((NameUseNode*)type)->dclnode = errorType;
        return 1;
    }
    while (dcl && dcl->tag == AliasDclTag && !(dcl->flags & FlagTypeAlias)) {
        INode *target = ((AliasDclNode*)dcl)->target;
        dcl = (target && isNameUseNode(target)) ? ((NameUseNode*)target)->dclnode : target;
    }
    if (dcl == NULL || dcl->tag != StructTag || ((StructNode*)dcl)->genericinfo == NULL)
        return 0;
    Name *generic = ((StructNode*)dcl)->namesym;
    if (dcl == (INode*)arrayTypeDcl)
        errorMsgNode(type, ErrorArrayTypeArgs,
            "Array is a type only with its element type: 'Array[T]' is the body of a run-time length, 'Array[T, n]' the array of n elements, and 'Array[T, n, m]' one with a size for each dimension.");
    // A trait whose every parameter is an associated type is written bare, and
    // names one trait only where a type meeting it says them
    else if (genericWrittenCount(((StructNode*)dcl)->genericinfo) == 0)
        errorMsgNode(type, ErrorAssocUnsaid,
            "%s has an associated type, which the type meeting it says, so it is named where a type meets it: a bound, '[C: %s]', or an 'is' entry. A virtual reference to such a trait is not built yet.",
            &generic->namestr, &generic->namestr);
    else
        errorMsgNode(type, ErrorArgCount,
            "%s is generic, so it is not a type: each of its instances is, written with its type arguments as %s[...].",
            &generic->namestr, &generic->namestr);
    // Bound to the error type from here on, so that nothing reached through this
    // name -- an alias's uses, a parameter's arguments -- reports it again
    ((NameUseNode*)type)->dclnode = errorType;
    return 1;
}

// Refuse a name that names a module or a module trait where a type must be, and
// return 1 if it is one. nameUseGroup answers such a name as a type, so
// isTypeNode does not tell it apart; left alone it reaches generation, which has
// no type to give it.
int itypeRefuseModule(INode *type) {
    if (!isNameUseNode(type))
        return 0;
    INode *dcl = nameUseGetDcl((NameUseNode*)type);
    if (dcl == NULL || (dcl->tag != ModuleTag && dcl->tag != ModTraitTag))
        return 0;
    errorMsgNode(type, ErrorNotType, "%s is a %s, not a type.",
        &((NameUseNode*)type)->namesym->namestr,
        dcl->tag == ModuleTag ? "module" : "module trait");
    // Bound to the error type from here on, as a bare generic is
    ((NameUseNode*)type)->dclnode = errorType;
    return 1;
}

// Type check node, expecting it to be a type. Give error and return 0, if not.
int itypeTypeCheck(TypeCheckState *pstate, INode **node) {
    int errorsBefore = errors;
    inodeTypeCheckAny(pstate, node);
    // A type that failed as it was checked -- an instance refused where it was
    // asked for -- was reported there, and stands as the error type from here
    // on, which nothing complains about again
    if (inodeIsError(*node)) {
        *node = errorType;
        return 0;
    }
    if (!isTypeNode(*node)) {
        // What checking it refused is the reason it is no type, and is said:
        // saying that it is no type as well is the same refusal twice
        if (errors != errorsBefore)
            *node = errorType;
        else
            errorMsgNode(*node, ErrorNotTyped, "Expected a type.");
        return 0;
    }
    if (itypeRefuseBareGeneric(*node) || itypeRefuseModule(*node))
        return 0;
    return 1;
}

// Return 1 if nominally (or structurally) identical, 0 otherwise
// Nodes must both be types, but may be name use or declare nodes
int itypeIsSame(INode *node1, INode *node2) {

    node1 = itypeGetTypeDcl(node1);
    node2 = itypeGetTypeDcl(node2);

    // If they are the same type name, types match
    if (node1 == node2)
        return 1;
    if (node1->tag != node2->tag)
        return 0;

    // For non-named types, equality is determined structurally
    // because they specify the same typed parts
    switch (node1->tag) {
    case RefTag: 
        return refIsSame((RefNode*)node1, (RefNode*)node2);
    case VirtRefTag:
        return refIsSame((RefNode*)node1, (RefNode*)node2);
    case ArrayRefTag:
        return arrayRefIsSame((RefNode*)node1, (RefNode*)node2);
    case PtrTag:
        return ptrEqual((StarNode*)node1, (StarNode*)node2);
    case ArrayTag:
        return arrayEqual((ArrayNode*)node1, (ArrayNode*)node2);
    case VectorTag:
        return vectorEqual((VectorNode*)node1, (VectorNode*)node2);
    case TTupleTag:
        return ttupleEqual((TupleNode*)node1, (TupleNode*)node2);
    case FnSigTag:
        return fnSigEqual((FnSigNode*)node1, (FnSigNode*)node2);
    case VoidTag:
        return 1;
    default:
        return 0;
    }
}

// Calculate the hash for a type to use in type table indexing
size_t itypeHash(INode *node) {
    INode *type = itypeGetTypeDcl(node);
    switch (type->tag) {
    case RefTag:
    case VirtRefTag:
        return refHash((RefNode*)type);
    case ArrayRefTag:
        return arrayRefHash((RefNode*)type);
    case PermTag:
        // A guard's permission is laid out as its lock is (itypeIsRunSame)
        if (((PermNode*)type)->lock)
            return ((size_t)((PermNode*)type)->lock) >> 3;
        return ((size_t)immPerm) >> 3;  // Hash for all static permissions is the same
    default:
        // Turn type's pointer into the hash, removing expected 0's in bottom bits
        return ((size_t)type) >> 3;
    }
}

// Return 1 if nominally (or structurally) identical at runtime, 0 otherwise
// Nodes must both be types, but may be name use or declare nodes
// Is a companion for indexing into the type table
int itypeIsRunSame(INode *node1, INode *node2) {

    node1 = itypeGetTypeDcl(node1);
    node2 = itypeGetTypeDcl(node2);
    // A guard's permission takes the room its lock does in the allocation's
    // header, and the reference is the same pointer as the lock-managed one
    if (node1->tag == PermTag && ((PermNode*)node1)->lock)
        node1 = (INode*)((PermNode*)node1)->lock;
    if (node2->tag == PermTag && ((PermNode*)node2)->lock)
        node2 = (INode*)((PermNode*)node2)->lock;

    // If they are the same type name, types match
    if (node1 == node2)
        return 1;
    if (node1->tag != node2->tag)
        return 0;

    // For non-named types, equality is determined structurally
    // because they specify the same typed parts
    switch (node1->tag) {
    case RefTag:
        return refIsRunSame((RefNode*)node1, (RefNode*)node2);
    case VirtRefTag:
        return refIsRunSame((RefNode*)node1, (RefNode*)node2);
    case ArrayRefTag:
        return arrayRefIsRunSame((RefNode*)node1, (RefNode*)node2);
    case PtrTag:
        return ptrEqual((StarNode*)node1, (StarNode*)node2);
    case ArrayTag:
        return arrayEqual((ArrayNode*)node1, (ArrayNode*)node2);
    case VectorTag:
        return vectorEqual((VectorNode*)node1, (VectorNode*)node2);
    case TTupleTag:
        return ttupleEqual((TupleNode*)node1, (TupleNode*)node2);
    case FnSigTag:
        return fnSigEqual((FnSigNode*)node1, (FnSigNode*)node2);
    case VoidTag:
        return 1;
    case PermTag:
        return 1;    // Static permissions are erased/equivalent at runtime
    default:
        return 0;
    }
}

// Is totype equivalent or a subtype of fromtype
TypeCompare itypeMatches(INode *totype, INode *fromtype, SubtypeConstraint constraint) {
    fromtype = itypeGetTypeDcl(fromtype);
    totype = itypeGetTypeDcl(totype);

    // If they are the same value type info, types match
    if (totype == fromtype)
        return EqMatch;

    // Either side already reported as bad matches anything. The diagnostic that
    // made it bad has been issued, and a mismatch derived from it says nothing
    // the programmer does not already know.
    if (totype == errorType || fromtype == errorType)
        return EqMatch;

    // Type-specific matching logic
    switch (totype->tag) {

    case UintNbrTag:
    case IntNbrTag:
    case FloatNbrTag:
        return nbrMatches(totype, fromtype, constraint);

    case StructTag:
        return structMatches((StructNode*)totype, fromtype, constraint);

    case TTupleTag:
        if (fromtype->tag == TTupleTag)
            return itypeIsSame(totype, fromtype) ? EqMatch : NoMatch;
        return NoMatch;

    case ArrayTag:
        if (fromtype->tag == ArrayTag)
            return arrayMatches((ArrayNode*)totype, (ArrayNode*)fromtype, constraint);
        return NoMatch;

    case FnSigTag:
        if (fromtype->tag == FnSigTag)
            return fnSigMatches((FnSigNode*)totype, (FnSigNode*)fromtype);
        return NoMatch;

    case RefTag:
        if (fromtype->tag == RefTag)
            return refMatches((RefNode*)totype, (RefNode*)fromtype, constraint);
        return NoMatch;

    case VirtRefTag:
        if (fromtype->tag == VirtRefTag)
            return refvirtMatches((RefNode*)totype, (RefNode*)fromtype, constraint);
        else if (fromtype->tag == RefTag)
            return refvirtMatchesRef((RefNode*)totype, (RefNode*)fromtype, constraint);
        return NoMatch;

    case ArrayRefTag:
        if (fromtype->tag == ArrayRefTag)
            return arrayRefMatches((RefNode*)totype, (RefNode*)fromtype, constraint);
        else if (fromtype->tag == RefTag)
            return arrayRefMatchesRef((RefNode*)totype, (RefNode*)fromtype, constraint);
        return NoMatch;

    case PtrTag:
        // A reference to a value is the address of it. A slice is not: it is an
        // address and a count, and the count is lost on the way to C, so the
        // pointer is asked for with 'as' (castTypeCheck)
        if (fromtype->tag == RefTag)
            return itypeIsSame(((RefNode*)fromtype)->vtexp, ((StarNode*)totype)->vtexp) ? ConvSubtype : NoMatch;
        if (fromtype->tag == PtrTag)
            return ptrMatches((StarNode*)totype, (StarNode*)fromtype, constraint);
        return NoMatch;

    case VoidTag:
        return fromtype->tag == VoidTag ? EqMatch : NoMatch;

    default:
        return itypeIsSame(totype, fromtype) ? EqMatch : NoMatch;
    }
}

// Return a type that is the supertype of both type nodes, or NULL if none found
INode *itypeFindSuper(INode *type1, INode *type2) {
    INode *typ1 = itypeGetTypeDcl(type1);
    INode *typ2 = itypeGetTypeDcl(type2);

    if (typ1->tag != typ2->tag)
        return NULL;
    if (itypeIsSame(typ1, typ2))
        return type1;
    switch (typ1->tag) {
    case UintNbrTag:
    case IntNbrTag:
    case FloatNbrTag:
        return nbrFindSuper(type1, type2);

    case StructTag:
        return structFindSuper(type1, type2);

    case RefTag:
    case VirtRefTag:
        return refFindSuper(type1, type2);

    // Slices meet only over a difference of permission: their element types
    // must be the same, since the elements lie one stride apart. A raw pointer
    // has no permission, so two pointer types that differ have none to join
    case ArrayRefTag:
        return refPermJoin(type1, type2);

    default:
        return NULL;
    }
}

// The type arguments a generic instance was instantiated with, or NULL when the
// declaration is not an instance of a generic.
//
// cloneNode stamps the instantiating node on every node of an instance, and for
// a generic instance that node is the call carrying the type arguments. It is
// required to be a call with a non-empty list of types. A macro expansion's node
// is not, and neither is the implementing struct that a trait's default method
// is cloned into: an inherited default is a copy, not an instance.
Nodes *itypeInstanceTypeArgs(INode *dclnode) {
    INode *instnode = dclnode->instnode;
    if (instnode == NULL
        || (instnode->tag != FnCallTag && instnode->tag != TypeLitTag
            && instnode->tag != ArrIndexTag && instnode->tag != FldAccessTag))
        return NULL;
    Nodes *typeargs = ((FnCallNode*)instnode)->args;
    if (typeargs == NULL || typeargs->used == 0)
        return NULL;
    // A number is an argument of a generic function's or type's value
    // parameter. A macro given numbers has the same shape of call, and is not an
    // instance.
    INode *callee = isNameUseNode(((FnCallNode*)instnode)->objfn)
        ? nameUseGetDcl((NameUseNode*)((FnCallNode*)instnode)->objfn) : NULL;
    int numbersok = callee && (callee->tag == FnDclTag || callee->tag == StructTag)
        && genericGetInfo(callee) != NULL;
    INode **argsp;
    uint32_t cnt;
    for (nodesFor(typeargs, cnt, argsp)) {
        if (*argsp == NULL || (!isTypeNode(*argsp) && !(numbersok && (*argsp)->tag == ULitTag)))
            return NULL;
    }
    return typeargs;
}

// Return true if type has a concrete and instantiable value. 
// Opaque structs, traits, functions will be false.
int itypeIsConcrete(INode *type) {
    INode *dcltype = itypeGetTypeDcl(type);
    return !(dcltype->flags & OpaqueType);
}

// The element type of a dynamically sized body whose length a reference to it
// carries, or NULL for any other type. 'str' is one, its elements bytes; the
// other is 'Array[T]', the instance of core's generic body of that name, its
// elements T. (An instance has no layout of its own to ask: the element is the
// type argument it was made with.)
INode *itypeLenBodyElem(INode *type) {
    INode *dcl = itypeGetTypeDcl(type);
    if (dcl == (INode*)strTypeDcl)
        return (INode*)u8Type;
    INode *instnode = dcl->instnode;
    if (dcl->tag != StructTag || instnode == NULL || arrayTypeDcl->genericinfo == NULL
        || (instnode->tag != FnCallTag && instnode->tag != TypeLitTag
            && instnode->tag != ArrIndexTag && instnode->tag != FldAccessTag)
        || !isNameUseNode(((FnCallNode*)instnode)->objfn)
        || nameUseGetDcl((NameUseNode*)((FnCallNode*)instnode)->objfn) != (INode*)arrayTypeDcl)
        return NULL;
    Nodes *typeargs = itypeInstanceTypeArgs(dcl);
    if (typeargs == NULL || typeargs->used != 1)
        return NULL;
    return nodesGet(typeargs, 0);
}

// Is this type 'Array[T]', the body of a run-time length?
int itypeIsArrayBody(INode *type) {
    INode *dcl = itypeGetTypeDcl(type);
    return dcl != (INode*)strTypeDcl && itypeLenBodyElem(type) != NULL;
}

// Is the size of a value of this type known at compile time ('Sized')?
int itypeIsSized(INode *type) {
    return itypeIsConcrete(type);
}

// Is the size of a value of this type known at compile time or carried by a
// reference to it ('DynSized')? A type with a size; an open trait, whose
// reference carries a vtable, which holds the size of what it points at; and a
// body such as 'str', whose reference carries a length. An '@unsized' enum is
// none of the last two: its variants differ in size, but a reference to it is
// thin and the size is read from the value's tag.
int itypeIsDynSized(INode *type) {
    INode *dcl = itypeGetTypeDcl(type);
    return itypeIsConcrete(type) || itypeLenBodyElem(type) != NULL
        || (dcl->tag == StructTag && itypeIsOpenTrait((StructNode*)dcl));
}

// Does this type declare 'Immutable' [Jon 6 Oct]? 'str' does, and any struct
// may with 'is Immutable'. It is declared and never granted, and a type holding
// an Immutable one is not for that reason Immutable.
int itypeIsImmutable(INode *type) {
    INode *dcl = itypeGetTypeDcl(type);
    return dcl->tag == StructTag && structDeclaresTrait((StructNode*)dcl, immutableTrait);
}

// How many hops of an infection path are worth following or printing. Ordinary
// code is one or two; the bound is here so that a pathological nesting -- or a
// by-value cycle already reported and still in the tree -- cannot run this off
// the stack or bury the diagnostic.
#define NoSizeChainMax 8

static INode *itypeNoSizeField(INode *dcltype, uint32_t depth);
static INode *itypeNoSizeElem(INode *dcltype, uint32_t depth);

// Is this an enum with a variant still being laid out?
//
// An enum's size is the largest of its variants, and generation is what computes
// that. Its own TypeChecked mark says only that its own fields are settled, which
// begins with the tag: its variants are laid out after that, each taking the enum
// as its base -- and when the enum was demanded by its first variant, the rest
// wait until that one is done (structTypeCheck). So the mark cannot be read as
// 'has a size' here, and one variant still in flight is exactly the case where
// the enum has none -- which is what a variant holding its own enum by value asks
// for. No member asks inside that window: members are checked only once every
// layout is done.
//
// In flight, not merely unfinished. A variant not yet begun is not on the demand
// stack, so it cannot close a cycle with the asker, and if it does hold the enum,
// its own field asks again once it is in flight, and is refused.
static INode *itypeVariantPending(INode *dcltype) {
    // TraitType and a derived list are both required: a *variant* carries the
    // closed flags too, inherited from its enum, and has no derived list at all.
    if (dcltype->tag != StructTag || !(dcltype->flags & TraitType)
        || !(dcltype->flags & (HasTagField | SameSize))
        || ((StructNode*)dcltype)->derived == NULL)
        return NULL;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(((StructNode*)dcltype)->derived, cnt, nodesp)) {
        if (((*nodesp)->flags & TypeChecking) && !((*nodesp)->flags & TypeChecked))
            return *nodesp;
    }
    return NULL;
}

// The two causes that mean a by-value cycle, which the message names
// (structLayoutCycle) where the layouts in flight show it
static char itypeInFlightCause[] = "is still being laid out, so it would have to contain itself. Break the cycle by holding it through a reference";
static char itypeVariantPendingCause[] = "is an enum with a variant still being laid out, so it would have to contain itself. Break the cycle by holding it through a reference";

// A type's name, for a diagnostic. See itype.h.
char *itypeName(INode *type) {
    INode *dcltype = itypeGetTypeDcl(type);
    switch (dcltype->tag) {
    case FnSigTag:
        return "a function signature";
    case ArrayTag:
        return "an array";
    case VectorTag: {
        // As it is written: its lane type and number of lanes
        static char vecnames[4][96];
        static unsigned vecnext;
        char *buf = vecnames[vecnext++ & 3];
        snprintf(buf, sizeof(vecnames[0]), "Vector[%s, %llu]", itypeName(vectorElemType(dcltype)),
            (unsigned long long)vectorLanes(dcltype));
        return buf;
    }
    case RefTag: case VirtRefTag: case ArrayRefTag: case PtrTag:
        return "a reference";
    case TTupleTag:
        return "a tuple";
    case VoidTag:
        // A type with no declaration to name it: a type argument, 'Result[void, E]', spells it so
        return "void";
    default:
        break;
    }
    // The body of a run-time length is named with its element, as it is written
    if (itypeIsArrayBody(dcltype)) {
        static char bodynames[4][96];
        static unsigned bodynext;
        char *elemname = itypeName(itypeLenBodyElem(dcltype));
        char *buf = bodynames[bodynext++ & 3];
        snprintf(buf, sizeof(bodynames[0]), "Array[%s]", elemname);
        return buf;
    }
    // A type already reported bad, or not inferred yet, has no name to give a
    // message about it: the first error stands alone
    if (dcltype == errorType || dcltype == unknownType)
        return "this type";
    Name *namesym = inodeGetName(dcltype);
    return namesym ? (char*)&namesym->namestr : "this type";
}

// This type's own reason for having no size, ignoring anything it caught from a
// field, or NULL when it has a size or is unsized only by infection.
//
// Order matters: a trait or an '@unsized' enum, and a struct infected by an
// unsized field, all carry OpaqueType, so each is asked before the plain
// declared-opaque reading that would otherwise absorb it.
static char *itypeNoSizeOwnCause(INode *dcltype, uint32_t depth) {
    // A reference of any kind is one or two pointers wide whatever it points at,
    // so it has a size from the moment it exists, even while its own check is in
    // flight. That happens without any cycle: an alias of '&Quad' written above
    // Quad demands Quad from inside the reference, and a method of Quad taking
    // the alias reaches the same reference again before it finishes.
    if (dcltype->tag == RefTag || dcltype->tag == VirtRefTag
        || dcltype->tag == ArrayRefTag || dcltype->tag == PtrTag)
        return NULL;

    // Still being laid out. Its own fields are what this walk is in the middle
    // of settling, so there is no size to give yet -- and no cycle check is
    // needed to say so, since a finished type would not be in this state.
    if ((dcltype->flags & TypeChecking) && !(dcltype->flags & TypeChecked))
        return itypeInFlightCause;

    // A type whose implementations differ in size has no one size: a trait,
    // whose implementers are open-ended, or an enum that declined the padding.
    // Asked before the pending question below, so that an '@unsized' enum held
    // by value inside one of its variants' layouts is refused because it will
    // never have a size, not because that variant has not finished.
    if (dcltype->tag == StructTag && (dcltype->flags & OpaqueType)
        && (dcltype->flags & TraitType) && !(dcltype->flags & SameSize))
        return (dcltype->flags & EnumType)
            ? "is an '@unsized' enum, so its variants differ in size. Reach it through a reference"
            : "is a trait whose implementations may differ in size. Use a virtual reference, '&<Trait>'";

    // An enum is laid out only once every variant is, whatever its own mark says
    if (itypeVariantPending(dcltype))
        return itypeVariantPendingCause;

    // An array is as unsized as its element, which is then the cause. One an
    // array literal or a tuple built was never refused as a written type is
    // (arrayTypeFinish), so it may carry no flag saying so
    if (dcltype->tag == ArrayTag && itypeNoSizeElem(dcltype, depth) != NULL)
        return NULL;

    if (!(dcltype->flags & OpaqueType))
        return NULL;

    // A function signature is a description of a call, not a value
    if (dcltype->tag == FnSigTag)
        return "is not a value at all. Use a reference to a function instead";

    // A body whose length a reference carries has no size of its own to hold
    if (itypeIsArrayBody(dcltype))
        return "is a dynamically sized body, whose length is carried by a reference to it. Hold it through a reference: '&Array[T]', 'Uni[Array[T]]', 'Rc[Array[T]]'";
    if (itypeLenBodyElem(dcltype) != NULL)
        return "is a dynamically sized body, whose length is carried by a reference to it. Hold it through a reference: '&str', 'Uni[str]', 'Rc[str]'";

    if (dcltype->tag == StructTag) {
        // Opacity is infectious. Where a field carried it, this type is not the
        // cause and the caller keeps walking.
        if (itypeNoSizeField(dcltype, depth) != NULL)
            return NULL;

        return "is declared @opaque, so this program is not told how large it is. Hold it through a reference";
    }

    return "has no known size, so it cannot be held by value";
}

// The first field of this struct whose own type has no size, or NULL if none
// does. This is the hop an infected type's size went missing across.
//
// Depth-bounded because the type graph it walks may be cyclic. A cycle through
// a reference is legal and terminates on its own -- a reference is not a struct
// -- but a by-value cycle that was already reported still sits in the tree, and
// this runs on error paths, where the tree is exactly the shape nothing checked.
static INode *itypeNoSizeField(INode *dcltype, uint32_t depth) {
    if (dcltype->tag != StructTag || depth >= NoSizeChainMax)
        return NULL;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&((StructNode*)dcltype)->fields, cnt, nodesp)) {
        INode *fldtype = itypeGetTypeDcl(((IExpNode*)*nodesp)->vtype);
        if (itypeNoSizeOwnCause(fldtype, depth + 1) != NULL
            || itypeNoSizeField(fldtype, depth + 1) != NULL
            || itypeNoSizeElem(fldtype, depth + 1) != NULL)
            return *nodesp;
    }
    return NULL;
}

// The element types of a tuple or an array type, or NULL for any other type
static Nodes *itypeElemTypes(INode *dcltype) {
    if (dcltype->tag == TTupleTag)
        return ((TupleNode*)dcltype)->elems;
    return dcltype->tag == ArrayTag ? ((ArrayNode*)dcltype)->elems : NULL;
}

// The first element of this tuple or array whose own type has no size, as the
// type it names, or NULL if none does or this is neither. A tuple or an array
// holds each element by value and is part of whatever holds it, so it is a hop
// the walk crosses like a field, but it has no declaration of its own to be the
// cause.
//
// An array is crossed only to an '@unsized' enum. A written array is held to its
// element's size where it is written (arrayTypeFinish), and crossing it for any
// other cause would report that again at whatever holds the array.
static INode *itypeNoSizeElem(INode *dcltype, uint32_t depth) {
    Nodes *elems = itypeElemTypes(dcltype);
    if (elems == NULL || depth >= NoSizeChainMax
        || (dcltype->tag == ArrayTag && itypeHeldUnsizedEnum(dcltype) == NULL))
        return NULL;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(elems, cnt, nodesp)) {
        // An array already refused for its element may hold no type there
        if (!isTypeNode(*nodesp))
            continue;
        INode *elemtype = itypeGetTypeDcl(*nodesp);
        if (itypeNoSizeOwnCause(elemtype, depth + 1) != NULL
            || itypeNoSizeField(elemtype, depth + 1) != NULL
            || itypeNoSizeElem(elemtype, depth + 1) != NULL)
            return elemtype;
    }
    return NULL;
}

// The '@unsized' enum a value of this type holds by value. See itype.h.
// No depth bound: a tuple or an array cannot hold itself, and a bound would let
// a value through
INode *itypeHeldUnsizedEnum(INode *type) {
    if (type == NULL || !isTypeNode(type))
        return NULL;
    INode *dcltype = itypeGetTypeDcl(type);
    if (dcltype->tag == StructTag)
        return (dcltype->flags & TraitType) && (dcltype->flags & EnumType) && !(dcltype->flags & SameSize)
            ? dcltype : NULL;
    Nodes *elems = itypeElemTypes(dcltype);
    if (elems == NULL)
        return NULL;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(elems, cnt, nodesp)) {
        INode *held = itypeHeldUnsizedEnum(*nodesp);
        if (held)
            return held;
    }
    return NULL;
}

// Refuse a use of an '@unsized' enum's value. See itype.h.
void itypeUnsizedEnumMsg(INode *node, INode *enumdcl, const char *use) {
    errorMsgNode(node, ErrorNoSize,
        "%s is an '@unsized' enum, so its value can't be %s; its variants differ in size. Reach it through a reference.",
        itypeName(enumdcl), use);
}

// Why this type cannot report a size. See itype.h.
char *itypeNoSizeCause(INode *type, INode **rootp) {
    INode *dcltype = itypeGetTypeDcl(type);
    // The types passed through to the cause, for a cycle's message
    INode *passed[NoSizeChainMax];
    uint32_t npassed = 0;
    uint32_t hops = 0;
    while (++hops <= NoSizeChainMax) {
        char *own = itypeNoSizeOwnCause(dcltype, 0);
        if (own) {
            if (rootp)
                *rootp = dcltype;
            // Only by-value containment lays a type out, so a size asked of
            // one still in flight closes a by-value cycle, named type by type
            // from the layouts in flight: "A contains B contains A by value"
            char *cycle = NULL;
            if (own == itypeInFlightCause)
                cycle = structLayoutCycle(dcltype, dcltype, passed, npassed);
            else if (own == itypeVariantPendingCause)
                cycle = structLayoutCycle(dcltype, itypeVariantPending(dcltype), passed, npassed);
            return cycle ? cycle : own;
        }
        // A tuple is part of the type holding it and is not named: the walk
        // goes straight to its element
        INode *elem = itypeNoSizeElem(dcltype, 0);
        if (elem != NULL) {
            dcltype = elem;
            continue;
        }
        INode *fld = itypeNoSizeField(dcltype, 0);
        if (fld == NULL)
            return NULL;
        passed[npassed++] = dcltype;
        dcltype = itypeGetTypeDcl(((IExpNode*)fld)->vtype);
    }
    if (rootp)
        *rootp = dcltype;
    return "has no known size, and the chain that led there is deeper than this message will follow";
}

// Name the path from an unsized type to its cause. See itype.h.
void itypeNoSizeExplain(INode *type) {
    INode *dcltype = itypeGetTypeDcl(type);
    uint32_t hops = 0;
    while (++hops <= NoSizeChainMax) {
        // Its own cause is what the diagnostic already said, so the walk ends
        // rather than repeating it
        if (itypeNoSizeOwnCause(dcltype, 0) != NULL)
            return;
        INode *elem = itypeNoSizeElem(dcltype, 0);
        if (elem != NULL) {
            dcltype = elem;
            continue;
        }
        INode *fld = itypeNoSizeField(dcltype, 0);
        if (fld == NULL)
            return;
        INode *fldtype = itypeGetTypeDcl(((IExpNode*)fld)->vtype);
        errorMsgNode(fld, Uncounted, "... %s has no size because its field %s has type %s",
            itypeName(dcltype), &inodeGetName(fld)->namestr, itypeName(fldtype));
        dcltype = fldtype;
    }
}

// Return true if type has zero size (e.g., void, empty struct)
int itypeIsZeroSize(INode *type) {
    INode *dcltype = itypeGetTypeDcl(type);
    return dcltype->flags & ZeroSizeType;
}

// Is this 'Never', the return type of a function that does not return? Asked
// of a declared type before it is type checked too, so a name use is followed
// only where name resolution bound it
int itypeIsNever(INode *type) {
    while (type && isNameUseNode(type) && ((NameUseNode *)type)->dclnode)
        type = ((NameUseNode *)type)->dclnode;
    return type != NULL && type == neverType;
}

// Return true if type implements move semantics
int itypeIsMove(INode *type) {
    INode *dcltype = itypeGetTypeDcl(type);
    // A tuple is like a struct: it moves when any of its elements does. It has
    // no declaration to carry the flag, so the question is asked of its elements.
    if (dcltype->tag == TTupleTag) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode*)dcltype)->elems, cnt, nodesp)) {
            if (itypeIsMove(*nodesp))
                return 1;
        }
        return 0;
    }
    return dcltype->flags & MoveType;
}

// Return true if this is an instantiation of a generic type, such as 'Box[i64]'.
//
// An instantiation is an unlowered FnCallNode until type check replaces it with
// the instance it names, and isTypeNode asks this so that the passes running
// before then -- name resolution's type-versus-value disambiguation, above all
// -- can tell one from a call. Without it '*Box[i64]' reads as a dereference,
// so an instantiation is a type everywhere but inside a composite type.
//
// What tells a generic from anything else is the GenericInfo its declaration
// carries: a generic is an ordinary FnDcl or StructNode with a type parameter
// list attached, which is also how genericSubstitute recognizes one. Only a
// struct's instantiation is a type: a generic function's names a function, and
// a macro's names a MacroDcl.
int itypeIsGenericType(INode *type) {
    if (type->tag != FnCallTag)
        return 0;
    FnCallNode *gentype = (FnCallNode*)type;
    // 'Pair[i32, f32](1, 2.)' is a value: its type is its objfn
    if (!isNameUseNode(gentype->objfn) || (gentype->flags & FlagNew))
        return 0;
    // 'Items[i64]' over a generic alias is the type its target comes to
    int genalias = aliasDclGeneric(((NameUseNode*)gentype->objfn)->dclnode) != NULL;
    INode *dclnode = nameUseGetDcl((NameUseNode*)gentype->objfn);
    if (!genalias && (dclnode == NULL || dclnode->tag != StructTag || genericGetInfo(dclnode) == NULL))
        return 0;
    return gentype->args != NULL && gentype->args->used > 0 && nodesGet(gentype->args, 0) != NULL;
}

// The region a managed reference type names at its head, 'Rc' in
// 'Rc[mut, Node]' or the generic 'R' in 'R[A][mut, Node]', as a struct whose
// 'is' list names RegionRef; else NULL. Only the head is asked about.
INode *itypeManagedRefRegion(INode *type) {
    FnCallNode *call = (FnCallNode*)type;
    if (call->tag != FnCallTag || !(call->flags & FlagIndex) || call->methfld != NULL)
        return NULL;
    INode *head = call->objfn;
    // A generic region, 'R[A]', resolves first, then the reference's brackets:
    // its first bracket group is its own type arguments, never a reference
    int instance = head->tag == FnCallTag && itypeIsGenericType(head);
    if (instance)
        head = ((FnCallNode*)head)->objfn;
    if (!isNameUseNode(head))
        return NULL;
    INode *dcl = nameUseGetDcl((NameUseNode*)head);
    if (dcl == NULL || dcl->tag != StructTag || !regionStructWritesRegionRef((StructNode*)dcl)
        || (genericGetInfo(dcl) != NULL) != instance)
        return NULL;
    return dcl;
}

// Is this a managed reference type, 'Rc[Node]' or 'Rc[mut, Node]'? It is a call
// node until type check lowers it into the reference node it names
// (fnCallLowerManagedRef), and is a type all the while, as a generic's
// instantiation is. A region's head with values in its brackets is no type
// but the region's value as a struct's literal, 'Rc[1usize]', which type check
// refuses for 'Rc(1usize)' (ErrorStructBracket). So
// every argument must be a type -- a permission is one -- or, in a generic's
// template, a type parameter still to be substituted.
// A type with a type joined to it by '+', 'Shape + Sendable', the sum the
// parser makes of a reference's markers (fnCallMarkSplit judges which they are)
static int itypeIsMarkedType(INode *node) {
    while (node != NULL && node->tag == FnCallTag && (node->flags & FlagOperator)) {
        FnCallNode *sum = (FnCallNode*)node;
        if (sum->methfld == NULL || !isNameUseNode(sum->methfld) || ((NameUseNode*)sum->methfld)->namesym != plusName
            || sum->args == NULL || sum->args->used != 1 || sum->objfn == NULL
            || !isNameUseNode(nodesGet(sum->args, 0)) || !isTypeNode(nodesGet(sum->args, 0)))
            return 0;
        node = sum->objfn;
    }
    return node != NULL && (isTypeNode(node) || inodeIsProvisionalType(node));
}

int itypeIsManagedRefType(INode *type) {
    if (type->tag != FnCallTag)
        return 0;
    FnCallNode *call = (FnCallNode*)type;
    if (call->args == NULL || call->args->used == 0 || itypeManagedRefRegion(type) == NULL)
        return 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(call->args, cnt, nodesp)) {
        if (*nodesp == NULL || !(isTypeNode(*nodesp) || inodeIsProvisionalType(*nodesp) || itypeIsMarkedType(*nodesp)))
            return 0;
    }
    return 1;
}

// Return drop function (or NULL) for type
INode *itypeGetDropFnDcl(INode *typenode) {
    INode *type = itypeGetTypeDcl(typenode);
    switch (type->tag) {
    case StructTag:
        return ((StructNode*)type)->dropfn;
    default:
        return NULL;
    }
}

// Whether a value of this type has anything to do when it dies in place: it is
// an owning reference whose release does something (its region's 'dealiasRef',
// or a 'Move' region's death), or its type has a drop function (a struct's or
// an enum's: its 'final', then each field's death, then its owners' release),
// or it is a tuple or an array holding any such value. This is what the
// 'finalize' intrinsic does (genlFinalizeAt), what a scope's end does to a
// local, and what 'needsFinal' answers, in Cone's terms. An owner into a
// region ref with neither -- a traced region's, whose values its collector
// frees -- has nothing to do.
//
// A struct or an enum is asked only for its drop: a type held by value is laid
// out, its drop settled, before any holder's is (structSetDropFn), and one held
// in a cycle was refused and has none.
int itypeNeedsFinal(INode *typenode) {
    if (itypeGetDropFnDcl(typenode) != NULL)
        return 1;
    INode *type = itypeGetTypeDcl(typenode);
    INode **nodesp;
    uint32_t cnt;
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        return regionReleaseActs(((RefNode *)type)->region);
    case TTupleTag:
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (itypeNeedsFinal(*nodesp))
                return 1;
        }
        return 0;
    case ArrayTag:
        return itypeNeedsFinal(arrayElemType(type));
    default:
        return 0;
    }
}
