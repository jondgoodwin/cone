/** Named lifetimes: on a function's signature, on a struct, and ordered
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"

#include <string.h>
#include <stdio.h>
#include <ctype.h>

// *********************
// Orders
// *********************

LifeOrder *newLifeOrder() {
    LifeOrder *order = memAllocBlk(sizeof(LifeOrder));
    order->pairs = NULL;
    order->at = NULL;
    order->count = 0;
    order->cap = 0;
    return order;
}

void lifeOrderAdd(LifeOrder *order, Name *longer, Name *shorter, INode *at) {
    if (order->count == order->cap) {
        uint32_t cap = order->cap ? order->cap << 1 : 4;
        Name **pairs = memAllocBlk(2 * cap * sizeof(Name *));
        INode **ats = memAllocBlk(cap * sizeof(INode *));
        if (order->count) {
            memcpy(pairs, order->pairs, 2 * order->count * sizeof(Name *));
            memcpy(ats, order->at, order->count * sizeof(INode *));
        }
        order->pairs = pairs;
        order->at = ats;
        order->cap = cap;
    }
    order->pairs[2 * order->count] = longer;
    order->pairs[2 * order->count + 1] = shorter;
    order->at[order->count++] = at;
}

LifeParms *newLifeParms() {
    LifeParms *parms = memAllocBlk(sizeof(LifeParms));
    parms->names = NULL;
    parms->contains = NULL;
    parms->order = NULL;
    parms->usedat = NULL;
    parms->count = 0;
    parms->inferred = 0;
    return parms;
}

int lifeParmsDeclare(LifeParms *parms, Name *name, INode *at) {
    for (uint32_t k = 0; k < parms->count; ++k) {
        if (parms->names[k] == name) {
            errorMsgNode(at, ErrorDupName, "'%s' is declared already.", &name->namestr);
            return 0;
        }
    }
    if (name == staticLifeName) {
        errorMsgNode(at, ErrorLifetimePlace, "''static' is the global lifetime: a struct declares lifetimes of its own.");
        return 0;
    }
    if (parms->count == LifeMaxSlots) {
        errorMsgNode(at, ErrorLifetimeArgs, "A struct declares at most %u lifetimes.", (unsigned)LifeMaxSlots);
        return 0;
    }
    Name **names = memAllocBlk((parms->count + 1) * sizeof(Name *));
    if (parms->count)
        memcpy(names, parms->names, parms->count * sizeof(Name *));
    names[parms->count++] = name;
    parms->names = names;
    return 1;
}

// An invariant lifetime is not erased: a key stays a key in the instance, and
// which brands are one and which apart is part of what it is instanced at.
// lifeCanonBrands then names them by first occurrence, so that one instance
// serves every use whose pattern of equal brands falls alike.
static Name *lifeErasedName(Name *name) {
    return lifeIsInvariant(name) ? name : NULL;
}

static int lifeArgsHoldBrand(Nodes *args);

INode *lifeErased(INode *type) {
    if (type == NULL)
        return type;
    switch (type->tag) {
    case NameUseTag:
    {
        LifeUse *lifeuse = ((NameUseNode *)type)->lifeuse;
        if (lifeuse == NULL)
            return type;
        NameUseNode *copy = memAllocBlk(sizeof(NameUseNode));
        memcpy(copy, type, sizeof(NameUseNode));
        copy->lifeuse = NULL;
        int anyinv = 0;
        for (uint32_t k = 0; lifeuse->names && k < lifeuse->count; ++k)
            anyinv |= lifeIsInvariant(lifeuse->names[k]);
        // A written argument that holds a brand keeps its own arguments, erased
        // in turn, so lifeCanonBrands numbers that brand with the caller's.
        int holdbrand = lifeuse->typeargs && lifeArgsHoldBrand(lifeuse->typeargs);
        if (anyinv || holdbrand) {
            LifeUse *erased = memAllocBlk(sizeof(LifeUse));
            erased->names = lifeuse->count ? memAllocBlk(lifeuse->count * sizeof(Name *)) : NULL;
            for (uint32_t k = 0; k < lifeuse->count; ++k)
                erased->names[k] = lifeErasedName(lifeuse->names[k]);
            erased->count = lifeuse->count;
            erased->typeargs = NULL;
            if (holdbrand) {
                erased->typeargs = newNodes(lifeuse->typeargs->used);
                INode **argp;
                uint32_t argcnt;
                for (nodesFor(lifeuse->typeargs, argcnt, argp))
                    nodesAdd(&erased->typeargs, isTypeNode(*argp) ? lifeErased(*argp) : *argp);
            }
            erased->at = lifeuse->at;
            erased->held = NULL;
            copy->lifeuse = erased;
        }
        return (INode *)copy;
    }
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        INode *vtexp = lifeErased(ref->vtexp);
        if (lifeErasedName(ref->lifename) == ref->lifename && vtexp == ref->vtexp && ref->bound == NULL
            && ref->scope == 0)
            return type;
        RefNode *copy = memAllocBlk(sizeof(RefNode));
        memcpy(copy, ref, sizeof(RefNode));
        copy->lifename = lifeErasedName(ref->lifename);
        copy->bound = NULL;
        copy->vtexp = vtexp;
        // An argument inferred from a borrow carries the caller's band, which
        // is no lifetime of the instance's: as a written type argument has
        // none, it has none. What the instance's body does with a T is the
        // loan walk's, which holds what a parameter lends as the caller's.
        copy->scope = 0;
        return (INode *)copy;
    }
    case PtrTag:
    {
        StarNode *ptr = (StarNode *)type;
        INode *vtexp = lifeErased(ptr->vtexp);
        if (vtexp == ptr->vtexp)
            return type;
        StarNode *copy = memAllocBlk(sizeof(StarNode));
        memcpy(copy, ptr, sizeof(StarNode));
        copy->vtexp = vtexp;
        return (INode *)copy;
    }
    case TTupleTag:
    {
        TupleNode *tuple = (TupleNode *)type;
        INode **nodesp;
        uint32_t cnt;
        int changed = 0;
        for (nodesFor(tuple->elems, cnt, nodesp)) {
            if (lifeErased(*nodesp) != *nodesp)
                changed = 1;
        }
        if (!changed)
            return type;
        TupleNode *copy = memAllocBlk(sizeof(TupleNode));
        memcpy(copy, tuple, sizeof(TupleNode));
        copy->elems = newNodes(tuple->elems->used);
        for (nodesFor(tuple->elems, cnt, nodesp))
            nodesAdd(&copy->elems, lifeErased(*nodesp));
        return (INode *)copy;
    }
    // A function type's lifetimes are what it promises: part of the type
    default:
        return type;
    }
}

// Does 'longer' last at least as long as 'shorter' by 'order': the same name,
// or reached from it through the order's pairs, '>=' being transitive? The
// unnamed lifetime (NULL) is one more name, ordered only where a pair says so
// (an implied bound, lifeImplied); ''static' outlasts every one, and is
// outlasted only where a type parameter's bound says so (lifeBoundName).
static int lifeOrdered(LifeOrder *order, Name *longer, Name *shorter) {
    if (longer == shorter || longer == staticLifeName)
        return 1;
    if (order == NULL)
        return 0;
    // A walk over a handful of pairs: each name reached is visited once
    Name *localseen[16];
    Name **seen = order->count < 16 ? localseen : memAllocBlk((order->count + 1) * sizeof(Name *));
    uint32_t nseen = 0;
    seen[nseen++] = longer;
    for (uint32_t next = 0; next < nseen; ++next) {
        Name *at = seen[next];
        for (uint32_t i = 0; i < order->count; ++i) {
            if (order->pairs[2 * i] != at)
                continue;
            Name *to = order->pairs[2 * i + 1];
            if (to == shorter)
                return 1;
            uint32_t k;
            for (k = 0; k < nseen && seen[k] != to; ++k)
                ;
            if (k == nseen)
                seen[nseen++] = to;
        }
    }
    return 0;
}

static int lifeOutlives(FnSigNode *sig, Name *longer, Name *shorter, int anon) {
    if (anon)
        return longer == shorter;
    return lifeOrdered(sig ? sig->lifeorder : NULL, longer, shorter);
}

// *********************
// The lifetimes a type holds
// *********************

// A set of lifetimes: each name once, the unnamed one as a flag
typedef struct {
    Name *local[8];
    Name **names;
    uint32_t cnt;
    uint32_t cap;
    uint8_t unnamed;
} LifeSet;

static void lifeSetInit(LifeSet *set) {
    set->names = set->local;
    set->cnt = 0;
    set->cap = 8;
    set->unnamed = 0;
}

static void lifeSetAdd(LifeSet *set, Name *name) {
    if (name == NULL) {
        set->unnamed = 1;
        return;
    }
    // ''static' ties a value to no caller lifetime, and an invariant lifetime
    // to none that ends: a key is no borrow
    if (name == staticLifeName || lifeIsInvariant(name))
        return;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if (set->names[i] == name)
            return;
    }
    if (set->cnt == set->cap) {
        Name **grown = memAllocBlk(2 * set->cap * sizeof(Name *));
        memcpy(grown, set->names, set->cnt * sizeof(Name *));
        set->names = grown;
        set->cap <<= 1;
    }
    set->names[set->cnt++] = name;
}

static int lifeSetHas(LifeSet *set, Name *name) {
    if (name == NULL)
        return set->unnamed;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if (set->names[i] == name)
            return 1;
    }
    return 0;
}

// Is this a borrowed reference to a function? A function is never a local, so
// such a borrow is global whatever is written on it (itypeCarriesBorrow).
static int lifeIsFnBorrow(RefNode *ref) {
    return ref->tag == RefTag && isTypeNode(ref->vtexp)
        && itypeGetTypeDcl(ref->vtexp)->tag == FnSigTag;
}

static int lifeIsBorrowRef(INode *typedcl) {
    return (typedcl->tag == RefTag || typedcl->tag == ArrayRefTag || typedcl->tag == VirtRefTag)
        && itypeGetTypeDcl(((RefNode *)typedcl)->region) == borrowRef
        && !lifeIsInvariant(((RefNode *)typedcl)->lifename);
}

StructNode *lifeSlotted(INode *type) {
    if (type == NULL || (isNameUseNode(type) && !isTypeNode(type)))
        return NULL;
    INode *dcl = itypeGetTypeDcl(type);
    return dcl && dcl->tag == StructTag && ((StructNode *)dcl)->lifeparms ? (StructNode *)dcl : NULL;
}

Name *lifeSlotName(INode *use, uint32_t k) {
    while (use->tag == AliasDclTag)
        use = ((AliasDclNode *)use)->target;
    if (use->tag != NameUseTag)
        return NULL;
    NameUseNode *nameuse = (NameUseNode *)use;
    if (nameuse->lifeuse && nameuse->lifeuse->names)
        return k < nameuse->lifeuse->count ? nameuse->lifeuse->names[k] : NULL;
    // 'Self' is the struct with its own lifetimes
    StructNode *strnode = lifeSlotted(use);
    if (nameuse->namesym == selfTypeName && strnode && k < strnode->lifeparms->count)
        return strnode->lifeparms->names[k];
    return NULL;
}

static void lifeGather(INode *type, int anon, LifeSet *set);

// Does a type, as a generic struct's field writes it, write a borrowed reference with no
// name? A generic's template is not yet checked: a reference there is still the '&' operator
// node. A type parameter writes none, whatever it is later made to be; a struct
// that is no template answers for itself.
static int lifeWritesUnnamed(INode *type) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case BorrowTag:
    case ArrayBorrowTag:
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        if (ref->tag != VirtRefTag && itypeGetTypeDcl(ref->region) == borrowRef && ref->lifename == NULL
            && !(ref->vtexp && isTypeNode(ref->vtexp) && itypeGetTypeDcl(ref->vtexp)->tag == FnSigTag))
            return 1;
        return lifeWritesUnnamed(ref->vtexp);
    }
    case PtrTag:
        return lifeWritesUnnamed(((StarNode *)type)->vtexp);
    case ArrayTag:
        return lifeWritesUnnamed(arrayElemType(type));
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (lifeWritesUnnamed(*nodesp))
                return 1;
        }
        return 0;
    }
    default:
        return itypeCarriesEndingBorrow(type);
    }
}

static int lifeStructWritesUnnamed(StructNode *generic) {
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&generic->fields, cnt, nodesp)) {
        if (lifeWritesUnnamed(((IExpNode *)*nodesp)->vtype))
            return 1;
    }
    return 0;
}

// A use of a type: a struct declaring lifetimes holds, where it holds a borrow
// at all, one per slot, as the use names it; a generic instance whose type
// arguments are kept holds what they hold; any other type holding a borrow
// holds it unnamed
static void lifeGatherUse(NameUseNode *use, int anon, LifeSet *set) {
    INode *dcl = itypeGetTypeDcl((INode *)use);
    if (dcl == NULL)
        return;
    LifeUse *lifeuse = use->lifeuse;
    // A bounded type argument, renamed: every borrow it holds is of one name
    if (lifeuse && lifeuse->held) {
        if (itypeCarriesEndingBorrow(dcl))
            lifeSetAdd(set, anon ? NULL : lifeuse->held);
        return;
    }
    if (dcl->tag != StructTag) {
        if (dcl != (INode *)use)
            lifeGather(dcl, anon, set);
        return;
    }
    StructNode *strnode = (StructNode *)dcl;
    if (strnode->lifeparms) {
        if (itypeCarriesEndingBorrow(dcl)) {
            for (uint32_t k = 0; k < strnode->lifeparms->count; ++k)
                lifeSetAdd(set, anon ? NULL : lifeSlotName((INode *)use, k));
        }
    }
    else if (!(lifeuse && lifeuse->typeargs) && itypeCarriesEndingBorrow(dcl))
        lifeSetAdd(set, NULL);
    if (lifeuse && lifeuse->typeargs) {
        // The borrow the struct writes itself, with no name (a field 'v: &T'), is the unnamed
        // one beside the type arguments' own: asked of the struct as declared, where a field
        // 'p: T' writes none, and not of the instance, where T = &str makes it a reference
        // (row 1409, ruling 6)
        if (strnode->instgeneric && !strnode->lifeparms && lifeStructWritesUnnamed((StructNode *)strnode->instgeneric))
            lifeSetAdd(set, NULL);
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(lifeuse->typeargs, cnt, nodesp))
            lifeGather(*nodesp, anon, set);
    }
}

// Gather the lifetimes a value of this type holds. 'anon' reads it as if no
// lifetime were written: what the signature would promise unannotated.
static void lifeGather(INode *type, int anon, LifeSet *set) {
    if (type == NULL)
        return;
    switch (type->tag) {
    case NameUseTag:
        if (isTypeNode(type))
            lifeGatherUse((NameUseNode *)type, anon, set);
        return;
    case AliasDclTag:
        lifeGather(((AliasDclNode *)type)->target, anon, set);
        return;
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        if (itypeGetTypeDcl(ref->region) == borrowRef) {
            // A key holds no lifetime that ends, nor does what it names,
            // which lives in its arena
            if (lifeIsFnBorrow(ref) || lifeIsInvariant(ref->lifename))
                return;
            lifeSetAdd(set, anon ? NULL : ref->lifename);
        }
        // What a bounded virtual reference points at holds borrows lasting
        // its bound: they may be of that lifetime
        if (ref->bound)
            lifeSetAdd(set, anon ? NULL : ref->bound);
        lifeGather(ref->vtexp, anon, set);
        return;
    }
    case PtrTag:
        lifeGather(((StarNode *)type)->vtexp, anon, set);
        return;
    case ArrayTag:
        lifeGather(arrayElemType(type), anon, set);
        return;
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp))
            lifeGather(*nodesp, anon, set);
        return;
    }
    // A struct reached as a declaration, not through a use, names nothing: any
    // borrow it holds is unnamed. So does any other type holding one. A
    // ''static' borrow, at any depth, holds no lifetime that ends.
    default:
        if (itypeCarriesEndingBorrow(type))
            lifeSetAdd(set, NULL);
        return;
    }
}

int lifeHolds(INode *type, Name *life) {
    if (life == staticLifeName)
        return 0;
    LifeSet set;
    lifeSetInit(&set);
    lifeGather(type, 0, &set);
    return lifeSetHas(&set, life);
}

// May a borrow of the lifetime 'life' be held where one of the set's is?
static int lifeNameFlowsSet(FnSigNode *sig, Name *life, LifeSet *to, int anon) {
    if (to->unnamed && lifeOutlives(sig, life, NULL, anon))
        return 1;
    for (uint32_t i = 0; i < to->cnt; ++i) {
        if (lifeOutlives(sig, life, to->names[i], anon))
            return 1;
    }
    return 0;
}

static int lifeSetFlows(FnSigNode *sig, LifeSet *from, LifeSet *to, int anon) {
    if (from->unnamed && lifeNameFlowsSet(sig, NULL, to, anon))
        return 1;
    for (uint32_t i = 0; i < from->cnt; ++i) {
        if (lifeNameFlowsSet(sig, from->names[i], to, anon))
            return 1;
    }
    return 0;
}

static int lifeFlowsAs(FnSigNode *sig, INode *from, INode *to, int anon) {
    LifeSet fromset, toset;
    lifeSetInit(&fromset);
    lifeSetInit(&toset);
    lifeGather(from, anon, &fromset);
    if (fromset.cnt == 0 && !fromset.unnamed)
        return 0;
    lifeGather(to, anon, &toset);
    return lifeSetFlows(sig, &fromset, &toset, anon);
}

int lifeFlows(FnSigNode *sig, INode *from, INode *to) {
    return lifeFlowsAs(sig, from, to, 0);
}

static int lifeNameFlowsAs(FnSigNode *sig, Name *life, INode *to, int anon) {
    LifeSet toset;
    lifeSetInit(&toset);
    lifeGather(to, anon, &toset);
    return lifeNameFlowsSet(sig, anon ? NULL : life, &toset, anon);
}

// *********************
// Parameters and their parts
// *********************

INode *lifeHeld(INode *parmtype) {
    INode *typedcl = itypeGetTypeDcl(parmtype);
    if (lifeIsBorrowRef(typedcl)) {
        if (lifeIsFnBorrow((RefNode *)typedcl))
            return NULL;
        INode *pointee = ((RefNode *)typedcl)->vtexp;
        return itypeCarriesEndingBorrow(pointee) ? pointee : NULL;
    }
    return itypeCarriesEndingBorrow(parmtype) ? parmtype : NULL;
}

INode *lifeHeldStatic(INode *parmtype) {
    INode *held = lifeHeld(parmtype);
    if (held)
        return held;
    INode *typedcl = itypeGetTypeDcl(parmtype);
    if (lifeIsBorrowRef(typedcl)) {
        if (lifeIsFnBorrow((RefNode *)typedcl))
            return NULL;
        INode *pointee = ((RefNode *)typedcl)->vtexp;
        return itypeCarriesBorrow(pointee) ? pointee : NULL;
    }
    return itypeCarriesBorrow(parmtype) ? parmtype : NULL;
}

int lifeIsOwnBorrow(INode *parmtype) {
    INode *typedcl = itypeGetTypeDcl(parmtype);
    return lifeIsBorrowRef(typedcl) && !lifeIsFnBorrow((RefNode *)typedcl)
        && ((RefNode *)typedcl)->lifename != staticLifeName;
}

static int lifePartFlowsAs(FnSigNode *sig, INode *parm, uint32_t part, INode *to, int anon);

int lifeCarry(FnSigNode *sig, INode *parm, INode *to, uint32_t *slots) {
    *slots = LifeAllSlots;
    if (sig == NULL)
        return LifeCarryWhole;
    // Into a place that can hold no stored borrow nothing is carried (the
    // same question loanStoredApart asks of a signature's own stores)
    if (to != NULL && !itypeMayHoldStoredBorrow(to))
        return LifeCarryNone;
    INode *typedcl = itypeGetTypeDcl(parm);
    int isref = lifeIsBorrowRef(typedcl);
    if (isref) {
        RefNode *ref = (RefNode *)typedcl;
        // A ''static' parameter's argument carries nothing but a global's
        // loans, and a function's borrow none
        if (ref->lifename == staticLifeName || lifeIsFnBorrow(ref))
            return LifeCarryWhole;
        // The argument's own borrow is the reference's outermost one: it is
        // compared with the result's outermost lifetime, as the body's check
        // does (Bug 122)
        if (lifePartFlowsAs(sig, parm, LifePartOwn, to, 0))
            return LifeCarryWhole;
    }
    INode *held = lifeHeld(parm);
    if (held == NULL)
        return LifeCarryNone;
    StructNode *strnode = lifeSlotted(held);
    if (strnode) {
        uint32_t mask = 0;
        for (uint32_t k = 0; k < strnode->lifeparms->count; ++k) {
            if (lifeNameFlowsAs(sig, lifeSlotName(held, k), to, 0))
                mask |= 1u << k;
        }
        if (mask == 0)
            return LifeCarryNone;
        *slots = mask;
        return LifeCarryHeld;
    }
    if (!lifeFlowsAs(sig, held, to, 0))
        return LifeCarryNone;
    return isref ? LifeCarryHeld : LifeCarryWhole;
}

// Gather the lifetimes of one part of what a parameter lends
static void lifePartGather(INode *parm, uint32_t part, int anon, LifeSet *set) {
    if (part == LifePartOwn) {
        lifeSetAdd(set, anon ? NULL : ((RefNode *)itypeGetTypeDcl(parm))->lifename);
        return;
    }
    INode *held = lifeHeld(parm);
    if (part == LifePartHeld)
        lifeGather(held, anon, set);
    else
        lifeSetAdd(set, anon || held == NULL ? NULL : lifeSlotName(held, part - LifePartSlot));
}

static int lifePartFlowsAs(FnSigNode *sig, INode *parm, uint32_t part, INode *to, int anon) {
    LifeSet partset, toset;
    lifeSetInit(&partset);
    lifeSetInit(&toset);
    lifePartGather(parm, part, anon, &partset);
    // A part holding only ''static' borrows (lifeHeldStatic) is global, and flows anywhere
    if (part != LifePartOwn && lifeHeld(parm) == NULL && lifeHeldStatic(parm) != NULL)
        return 1;
    // A parameter's own borrow handed back as a borrowed reference is that
    // reference's outermost borrow: it must outlast the outermost lifetime
    // the result names, not any lifetime named inside the result's type
    // (Bug 122: a '&'static Node['a]' is no place for a borrow of ''a')
    INode *todcl = to ? itypeGetTypeDcl(to) : NULL;
    if (part == LifePartOwn && !anon && todcl && todcl->tag == RefTag && lifeIsBorrowRef(todcl)
        && !lifeIsFnBorrow((RefNode *)todcl) && !lifeIsInvariant(((RefNode *)todcl)->lifename)) {
        Name *outer = ((RefNode *)todcl)->lifename;
        if (outer == staticLifeName)
            return partset.cnt == 0 && !partset.unnamed;
        lifeSetAdd(&toset, outer);
        return lifeSetFlows(sig, &partset, &toset, anon);
    }
    lifeGather(to, anon, &toset);
    return lifeSetFlows(sig, &partset, &toset, anon);
}

int lifePartFlows(FnSigNode *sig, INode *parm, uint32_t part, INode *to) {
    return lifePartFlowsAs(sig, parm, part, to, 0);
}

static Nodes *lifeTpArgs(INode *use, StructNode *root);
static StructNode *lifeTpTemplate(StructNode *inst);

int lifePartFlowsSlots(FnSigNode *sig, INode *parm, uint32_t part, INode *to, uint32_t slots, int all) {
    StructNode *strnode = lifeSlotted(to);
    if (strnode == NULL) {
        // A tp-slotted result: the slots are the type arguments the signature wrote
        StructNode *root = lifeTpSlotted(to);
        Nodes *args = root && !lifeStructWritesUnnamed(lifeTpTemplate(root)) ? lifeTpArgs(to, root) : NULL;
        if (args == NULL || (part != LifePartOwn && lifeHeld(parm) == NULL && lifeHeldStatic(parm) != NULL))
            return lifePartFlows(sig, parm, part, to);
        LifeSet partset;
        lifeSetInit(&partset);
        lifePartGather(parm, part, 0, &partset);
        int any = 0;
        for (uint32_t k = 0; k < args->used; ++k) {
            if (!(slots & (1u << k)))
                continue;
            LifeSet slotset;
            lifeSetInit(&slotset);
            lifeGather(nodesGet(args, k), 0, &slotset);
            if (lifeSetFlows(sig, &partset, &slotset, 0))
                any = 1;
            else if (all)
                return 0;
        }
        return any;
    }
    LifeSet partset;
    lifeSetInit(&partset);
    lifePartGather(parm, part, 0, &partset);
    int any = 0;
    for (uint32_t k = 0; k < strnode->lifeparms->count; ++k) {
        if (!(slots & (1u << k)))
            continue;
        LifeSet slotset;
        lifeSetInit(&slotset);
        lifeSetAdd(&slotset, lifeSlotName(to, k));
        int flows = lifeSetFlows(sig, &partset, &slotset, 0);
        if (flows)
            any = 1;
        else if (all)
            return 0;
    }
    return any;
}

int lifeSlotsApart(FnSigNode *sig, INode *pointee) {
    StructNode *strnode = lifeSlotted(pointee);
    if (strnode == NULL)
        return 1;
    LifeParms *parms = strnode->lifeparms;
    if (parms->count <= 1)
        return 1;
    if (sig == NULL)
        return 0;
    for (uint32_t k = 0; k < parms->count; ++k) {
        Name *named = lifeSlotName(pointee, k);
        for (uint32_t j = 0; j < parms->count; ++j) {
            if (j == k)
                continue;
            Name *other = lifeSlotName(pointee, j);
            if (other == named)
                return 0;
            // Borrows of slot 'j' may go into slot 'k' here: only where the
            // struct says so, so that a read of 'k' carries them anyway
            if (lifeOutlives(sig, other, named, 0) && !(parms->contains[k] & (1u << j)))
                return 0;
        }
    }
    return 1;
}

// *********************
// Structs
// *********************

uint32_t lifeFieldSlots(StructNode *strnode, FieldDclNode *field) {
    if (field->lifeknown)
        return field->lifeslots;
    uint32_t mask = 0;
    LifeParms *parms = strnode->lifeparms;
    if (parms && field->vtype && field->vtype != unknownType) {
        LifeSet set;
        lifeSetInit(&set);
        lifeGather(field->vtype, 0, &set);
        for (uint32_t k = 0; k < parms->count; ++k) {
            if (lifeSetHas(&set, parms->names[k]))
                mask |= 1u << k;
        }
    }
    field->lifeslots = mask;
    field->lifeknown = 1;
    return mask;
}

// Does what a reference points at write a borrow of its own with no name? A generic
// instance answers by its declaration (lifeStructWritesUnnamed): the unnamed borrows of
// its type arguments are what its type parameters hold, which no slot names. Any other
// type that holds an unnamed borrow writes it.
static int lifePointeeWritesUnnamed(INode *pointee) {
    if (pointee->tag == NameUseTag && isTypeNode(pointee)) {
        INode *dcl = itypeGetTypeDcl(pointee);
        LifeUse *lifeuse = ((NameUseNode *)pointee)->lifeuse;
        if (dcl && dcl->tag == StructTag && lifeuse && lifeuse->typeargs
                && ((StructNode *)dcl)->instgeneric && !((StructNode *)dcl)->lifeparms)
            return lifeStructWritesUnnamed((StructNode *)((StructNode *)dcl)->instgeneric);
    }
    return 1;
}

uint32_t lifeTargetSlots(StructNode *strnode, uint32_t slots, INode *reftype) {
    INode *typedcl = itypeGetTypeDcl(reftype);
    LifeParms *parms = strnode->lifeparms;
    if (parms == NULL || (typedcl->tag != RefTag && typedcl->tag != ArrayRefTag))
        return slots;
    INode *pointee = ((RefNode *)typedcl)->vtexp;
    LifeSet set;
    lifeSetInit(&set);
    lifeGather(pointee, 0, &set);
    if (set.unnamed && lifePointeeWritesUnnamed(pointee))
        return slots;
    uint32_t mask = 0;
    for (uint32_t k = 0; k < parms->count; ++k) {
        if (lifeSetHas(&set, parms->names[k]))
            mask |= 1u << k;
    }
    return mask & slots;
}

uint32_t lifeSlotsReach(StructNode *strnode, uint32_t slots) {
    LifeParms *parms = strnode->lifeparms;
    if (parms == NULL)
        return slots;
    uint32_t reach = slots;
    for (uint32_t k = 0; k < parms->count; ++k) {
        if (slots & (1u << k))
            reach |= parms->contains[k];
    }
    return reach;
}

uint32_t lifeFieldTag(StructNode *strnode, FieldDclNode *field) {
    uint32_t slots = lifeFieldSlots(strnode, field);
    if (slots == 0 || (slots & (slots - 1)))
        return 0;
    uint32_t k = 0;
    while (!(slots & (1u << k)))
        ++k;
    return k + 1;
}

// *********************
// A generic's type parameters as slots (row 1410, R3)
// *********************

// The generic an instance was made from: row 1409 remembers it on a struct instance, and an
// enum instance's instantiation is found by the call that made it
static StructNode *lifeTpTemplate(StructNode *inst) {
    if (inst->instgeneric)
        return inst->instgeneric->tag == StructTag ? (StructNode *)inst->instgeneric : NULL;
    INode *instnode = inst->instnode;
    if (instnode == NULL || instnode->tag != FnCallTag || !isNameUseNode(((FnCallNode *)instnode)->objfn))
        return NULL;
    INode *dcl = nameUseGetDcl((NameUseNode *)((FnCallNode *)instnode)->objfn);
    // A variant written with its arguments ('Ok[T, E](v)') names the variant: its enum is the generic
    if (dcl && dcl != (INode *)inst && dcl->tag == StructTag && ((StructNode *)dcl)->basetrait) {
        StructNode *base = structBaseTraitDcl((StructNode *)dcl);
        if (base && base->genericinfo)
            dcl = (INode *)base;
    }
    return dcl && dcl != (INode *)inst && dcl->tag == StructTag && ((StructNode *)dcl)->genericinfo
        ? (StructNode *)dcl : NULL;
}

// A struct or enum with no declared lifetimes, made from a generic: each of the generic's
// type parameters is a slot, numbered by its place among them, and a loan a field typed by
// one puts in is tagged with it. A variant of a generic enum answers by its enum. Returns the
// instance that holds the fields' declaration: the struct itself, or the enum of the variant.
StructNode *lifeTpSlotted(INode *type) {
    if (type == NULL || (isNameUseNode(type) && !isTypeNode(type)))
        return NULL;
    INode *dcl = itypeGetTypeDcl(type);
    if (dcl == NULL || dcl->tag != StructTag)
        return NULL;
    StructNode *strnode = (StructNode *)dcl;
    if (strnode->lifeparms)
        return NULL;
    StructNode *root = strnode;
    if (strnode->basetrait) {
        root = structBaseTraitDcl(strnode);
        if (root == NULL)
            return NULL;
    }
    StructNode *tpl = lifeTpTemplate(root);
    if (tpl == NULL || root->lifeparms)
        return NULL;
    GenericInfo *info = tpl->genericinfo;
    if (info == NULL || info->parms == NULL || info->parms->used == 0 || info->parms->used > LifeMaxSlots)
        return NULL;
    return root;
}

// Which of a generic's type parameters a field's type, as the template writes it, holds:
// bits by place; LifeAllSlots where it writes a borrow of its own or something not known
static uint32_t lifeTpGather(INode *type, Nodes *parms) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case BorrowTag:
    case ArrayBorrowTag:
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        if (ref->tag != VirtRefTag && itypeGetTypeDcl(ref->region) != borrowRef)
            return lifeTpGather(ref->vtexp, parms);
        return LifeAllSlots;
    }
    case PtrTag:
        return lifeTpGather(((StarNode *)type)->vtexp, parms);
    case ArrayTag:
        return lifeTpGather(arrayElemType(type), parms);
    case TTupleTag:
    {
        uint32_t mask = 0;
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp))
            mask |= lifeTpGather(*nodesp, parms);
        return mask;
    }
    case FnCallTag:
    {
        FnCallNode *app = (FnCallNode *)type;
        if (!isNameUseNode(app->objfn) || app->args == NULL)
            return LifeAllSlots;
        INode *callee = nameUseGetDcl((NameUseNode *)app->objfn);
        if (callee == NULL || callee->tag != StructTag || ((StructNode *)callee)->lifeparms
                || lifeStructWritesUnnamed((StructNode *)callee))
            return LifeAllSlots;
        uint32_t mask = 0;
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(app->args, cnt, nodesp))
            mask |= lifeTpGather(*nodesp, parms);
        return mask;
    }
    case NameUseTag:
    {
        INode *dcl = ((NameUseNode *)type)->dclnode;
        if (dcl && dcl->tag == GenVarDclTag) {
            uint32_t k = 0;
            INode **nodesp;
            uint32_t cnt;
            for (nodesFor(parms, cnt, nodesp)) {
                // By name: the field's use may name the declaration's copy
                if (*nodesp == dcl || (*nodesp)->tag == GenVarDclTag
                        && ((GenVarDclNode *)*nodesp)->namesym == ((GenVarDclNode *)dcl)->namesym)
                    return 1u << k;
                ++k;
            }
            return LifeAllSlots;
        }
        if (dcl && dcl->tag == StructTag)
            return ((StructNode *)dcl)->lifeparms || lifeStructWritesUnnamed((StructNode *)dcl) ? LifeAllSlots : 0;
        return itypeCarriesEndingBorrow(type) ? LifeAllSlots : 0;
    }
    default:
        return LifeAllSlots;
    }
}

// The template's field that a field of an instance, or of one of an enum instance's variants, is made from
static FieldDclNode *lifeTpTemplateField(StructNode *root, StructNode *owner, FieldDclNode *field, Nodes **parms) {
    StructNode *tpl = lifeTpTemplate(root);
    *parms = tpl->genericinfo->parms;
    StructNode *tplowner = tpl;
    if (owner != root) {
        // A variant: the same place in the template enum's list
        if (root->derived == NULL || tpl->derived == NULL || root->derived->used != tpl->derived->used)
            return NULL;
        uint32_t j;
        for (j = 0; j < root->derived->used; ++j) {
            if (nodesGet(root->derived, j) == (INode *)owner)
                break;
        }
        if (j == root->derived->used)
            return NULL;
        tplowner = (StructNode *)nodesGet(tpl->derived, j);
    }
    if (tplowner == NULL || tplowner->tag != StructTag)
        return NULL;
    // By name: a variant's instance has its tag field ahead of the fields its generic wrote
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&tplowner->fields, cnt, nodesp)) {
        if (((FieldDclNode *)*nodesp)->namesym == field->namesym)
            return (FieldDclNode *)*nodesp;
    }
    return NULL;
}

uint32_t lifeTpFieldSlots(StructNode *holder, FieldDclNode *field) {
    // An answer of 'all' may have been cached by a question asked before the template was
    // ready, or of the field as a declared struct's: ask again, and keep only a better one
    if (field->lifeknown && field->lifeslots != LifeAllSlots)
        return field->lifeslots;
    uint32_t mask = LifeAllSlots;
    StructNode *root = lifeTpSlotted((INode *)holder);
    if (root) {
        Nodes *parms;
        FieldDclNode *tplfield = lifeTpTemplateField(root, holder, field, &parms);
        if (tplfield && tplfield->vtype)
            mask = lifeTpGather(tplfield->vtype, parms);
    }
    if (mask != LifeAllSlots) {
        field->lifeslots = mask;
        field->lifeknown = 1;
    }
    return mask;
}

uint32_t lifeTpFieldTag(StructNode *holder, FieldDclNode *field) {
    uint32_t slots = lifeTpFieldSlots(holder, field);
    if (slots == 0 || slots == LifeAllSlots || (slots & (slots - 1)))
        return 0;
    uint32_t k = 0;
    while (!(slots & (1u << k)))
        ++k;
    return k + 1;
}

// The type arguments a use of a tp-slotted instance was written with, one per slot of its
// generic, or NULL where they are not all known (no borrow in any of them, an alias, ...)
static Nodes *lifeTpArgs(INode *use, StructNode *root) {
    while (use->tag == AliasDclTag)
        use = ((AliasDclNode *)use)->target;
    if (use->tag != NameUseTag || ((NameUseNode *)use)->lifeuse == NULL)
        return NULL;
    Nodes *args = ((NameUseNode *)use)->lifeuse->typeargs;
    StructNode *tpl = lifeTpTemplate(root);
    if (args == NULL || tpl == NULL || args->used != tpl->genericinfo->parms->used)
        return NULL;
    return args;
}

uint32_t lifeCarrySlots(FnSigNode *sig, INode *parm, INode *to) {
    if (sig == NULL || to == NULL)
        return LifeAllSlots;
    StructNode *root = lifeTpSlotted(to);
    // A struct writing a borrow of its own, outside its type arguments, holds it in no slot
    if (root == NULL || lifeStructWritesUnnamed(lifeTpTemplate(root)))
        return LifeAllSlots;
    Nodes *args = lifeTpArgs(to, root);
    if (args == NULL)
        return LifeAllSlots;
    // What the argument lends: its own borrow and all it holds
    LifeSet partset;
    lifeSetInit(&partset);
    INode *typedcl = itypeGetTypeDcl(parm);
    if (lifeIsBorrowRef(typedcl))
        lifePartGather(parm, LifePartOwn, 0, &partset);
    INode *held = lifeHeld(parm);
    if (held)
        lifeGather(held, 0, &partset);
    // Nothing that ends: a global's loans only, which flow anywhere
    if (partset.cnt == 0 && !partset.unnamed)
        return LifeAllSlots;
    uint32_t mask = 0;
    for (uint32_t k = 0; k < args->used; ++k) {
        LifeSet slotset;
        lifeSetInit(&slotset);
        lifeGather(nodesGet(args, k), 0, &slotset);
        if (lifeSetFlows(sig, &partset, &slotset, 0))
            mask |= 1u << k;
    }
    return mask == 0 ? LifeAllSlots : mask;
}

int lifeTpSlotsApart(FnSigNode *sig, INode *pointee) {
    StructNode *root = lifeTpSlotted(pointee);
    if (root == NULL)
        return 0;
    Nodes *args = lifeTpArgs(pointee, root);
    if (args == NULL)
        return 0;
    if (args->used <= 1)
        return 1;
    if (sig == NULL || lifeStructWritesUnnamed(lifeTpTemplate(root)))
        return 0;
    for (uint32_t k = 0; k < args->used; ++k) {
        LifeSet into;
        lifeSetInit(&into);
        lifeGather(nodesGet(args, k), 0, &into);
        // A slot holding no borrow can take none
        if (into.cnt == 0 && !into.unnamed)
            continue;
        for (uint32_t j = 0; j < args->used; ++j) {
            if (j == k)
                continue;
            LifeSet from;
            lifeSetInit(&from);
            lifeGather(nodesGet(args, j), 0, &from);
            // Borrows of slot 'j' may go into slot 'k' when one of its lifetimes lasts as long
            // as one of slot 'k's (the same name included)
            if (lifeSetFlows(sig, &from, &into, 0))
                return 0;
        }
    }
    return 1;
}

// The slot a struct declares a name as, or -1
static int lifeSlotOf(LifeParms *parms, Name *name) {
    for (uint32_t k = 0; k < parms->count; ++k) {
        if (parms->names[k] == name)
            return (int)k;
    }
    return -1;
}

void lifeStructDeclare(StructNode *strnode) {
    LifeParms *parms = strnode->lifeparms;
    if (parms == NULL)
        return;
    INode **nodesp;
    uint32_t cnt;
    // A struct declaring none takes the one name its fields write
    if (parms->count == 0 && parms->usedat) {
        Name *first = ((NameUseNode *)nodesGet(parms->usedat, 0))->namesym;
        int one = 1;
        for (nodesFor(parms->usedat, cnt, nodesp)) {
            if (((NameUseNode *)*nodesp)->namesym != first)
                one = 0;
        }
        if (one) {
            parms->names = memAllocBlk(sizeof(Name *));
            parms->names[0] = first;
            parms->count = 1;
            parms->inferred = 1;
        }
    }
    // Every other name a field writes is declared, or it is a mistake: a
    // misspelled name would otherwise be one more lifetime, unrelated to all
    Name *reported[LifeMaxSlots + 1];
    uint32_t nreported = 0;
    if (parms->usedat) {
        for (nodesFor(parms->usedat, cnt, nodesp)) {
            Name *name = ((NameUseNode *)*nodesp)->namesym;
            if (lifeSlotOf(parms, name) >= 0)
                continue;
            uint32_t r;
            for (r = 0; r < nreported && reported[r] != name; ++r)
                ;
            if (r < nreported)
                continue;
            if (nreported <= LifeMaxSlots)
                reported[nreported++] = name;
            if (parms->count == 0)
                errorMsgNode(*nodesp, ErrorLifetimeUndeclared,
                    "%s's fields name more than one lifetime, so its brackets declare each: '%s' is not declared ('struct %s['a, 'b] {...}').",
                    &strnode->namesym->namestr, &name->namestr, &strnode->namesym->namestr);
            else
                errorMsgNode(*nodesp, ErrorLifetimeUndeclared,
                    "'%s' is not one of the lifetimes %s declares in its brackets.",
                    &name->namestr, &strnode->namesym->namestr);
        }
        parms->usedat = NULL;
    }
    // Its order is among its own lifetimes
    if (parms->order) {
        for (uint32_t i = 0; i < parms->order->count; ++i) {
            for (int side = 0; side < 2; ++side) {
                Name *name = parms->order->pairs[2 * i + side];
                if (lifeSlotOf(parms, name) < 0)
                    errorMsgNode(parms->order->at[i], ErrorLifetimeUndeclared,
                        "'%s' is not one of the lifetimes %s declares, so its 'where' clause cannot order it.",
                        &name->namestr, &strnode->namesym->namestr);
            }
        }
    }
    // What borrows each slot's places may hold: its own, and, by its order,
    // those of every slot lasting at least as long
    parms->contains = memAllocBlk((parms->count ? parms->count : 1) * sizeof(uint32_t));
    for (uint32_t k = 0; k < parms->count; ++k) {
        parms->contains[k] = 1u << k;
        for (uint32_t j = 0; j < parms->count; ++j) {
            if (j != k && lifeOrdered(parms->order, parms->names[j], parms->names[k]))
                parms->contains[k] |= 1u << j;
        }
    }
    // An enum's variants are written in its names
    if (strnode->derived) {
        for (nodesFor(strnode->derived, cnt, nodesp))
            ((StructNode *)*nodesp)->lifeparms = parms;
    }
}

void lifeStructCheck(StructNode *strnode) {
    // An instance's fields hold what its type arguments do, unnamed or not
    if (strnode->lifeparms == NULL || strnode->instnode)
        return;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&strnode->fields, cnt, nodesp)) {
        FieldDclNode *field = (FieldDclNode *)*nodesp;
        if (field->tag != FieldDclTag || (field->flags & (IsMixin | IsTagField)))
            continue;
        if (lifeHolds(field->vtype, NULL))
            errorMsgNode((INode *)field, ErrorLifetimeUndeclared,
                "%s declares its lifetimes, so every borrow it holds names one: '%s' holds a borrow of none ('&'a T', or 'Holder['a]' for a struct holding one).",
                &strnode->namesym->namestr, &field->namesym->namestr);
    }
}

// The kept arguments of a generic instance: only where one holds a borrow
static int lifeArgsHoldBorrow(Nodes *args) {
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(args, cnt, nodesp)) {
        if (isTypeNode(*nodesp) && itypeCarriesBorrow(*nodesp))
            return 1;
    }
    return 0;
}

// Does one of a generic instance's arguments carry a brand, an invariant
// lifetime the instance keeps, named by its first occurrence (lifeCanonBrands)?
static int lifeArgsHoldBrand(Nodes *args) {
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(args, cnt, nodesp)) {
        if (isTypeNode(*nodesp) && lifeTypeHasBrands(*nodesp))
            return 1;
    }
    return 0;
}

void lifeUseInstance(NameUseNode *instuse, INode *genuse, Nodes *typeargs) {
    LifeUse *genlife = genuse && genuse->tag == NameUseTag ? ((NameUseNode *)genuse)->lifeuse : NULL;
    int keep = typeargs && (lifeArgsHoldBorrow(typeargs) || lifeArgsHoldBrand(typeargs));
    if (genlife == NULL && !keep)
        return;
    LifeUse *lifeuse = memAllocBlk(sizeof(LifeUse));
    lifeuse->names = genlife ? genlife->names : NULL;
    lifeuse->count = genlife ? genlife->count : 0;
    lifeuse->at = genlife ? genlife->at : NULL;
    lifeuse->typeargs = keep ? typeargs : NULL;
    lifeuse->held = NULL;
    instuse->lifeuse = lifeuse;
}

void lifeUseCheck(NameUseNode *use) {
    LifeUse *lifeuse = use->lifeuse;
    if (lifeuse == NULL || lifeuse->names == NULL)
        return;
    INode *dcl = itypeGetTypeDcl((INode *)use);
    StructNode *strnode = dcl && dcl->tag == StructTag ? (StructNode *)dcl : NULL;
    INode *at = lifeuse->at ? lifeuse->at : (INode *)use;
    if (strnode == NULL || strnode->lifeparms == NULL || strnode->lifeparms->count == 0) {
        errorMsgNode(at, ErrorLifetimeArgs, "%s declares no lifetimes, so a use of it names none.",
            &use->namesym->namestr);
        lifeuse->names = NULL;
    }
    else if (strnode->lifeparms->count != lifeuse->count) {
        errorMsgNode(at, ErrorLifetimeArgs, "%s declares %u lifetime%s, and a use names each of them, in order, or none.",
            &use->namesym->namestr, (unsigned)strnode->lifeparms->count, strnode->lifeparms->count == 1 ? "" : "s");
        lifeuse->names = NULL;
    }
    else {
        // An invariant lifetime's place takes an invariant one, and an
        // ordinary one's an ordinary one
        for (uint32_t k = 0; k < lifeuse->count; ++k) {
            if (lifeIsInvariant(strnode->lifeparms->names[k]) != lifeIsInvariant(lifeuse->names[k])) {
                errorMsgNode(at, ErrorLifetimeInvariant,
                    "%s declares '%s' %s, so its use names %s lifetime there, not '%s'.",
                    &use->namesym->namestr, &strnode->lifeparms->names[k]->namestr,
                    lifeIsInvariant(strnode->lifeparms->names[k]) ? "invariant" : "an ordinary lifetime",
                    lifeIsInvariant(strnode->lifeparms->names[k]) ? "an invariant" : "an ordinary",
                    &lifeuse->names[k]->namestr);
                lifeuse->names = NULL;
                return;
            }
        }
    }
}

// *********************
// Signatures
// *********************

// One implied pair, 'longer' >= 'shorter', unless it is one name
static void lifeImpliedAdd(LifeOrder **order, Name *longer, Name *shorter, INode *at) {
    if (longer == shorter)
        return;
    if (*order == NULL)
        *order = newLifeOrder();
    lifeOrderAdd(*order, longer, shorter, at);
}

// Add to 'order' what a type implies of the lifetimes it names: what a struct
// it uses orders, in the names the use gives, and, for a borrow of a value
// holding lifetimes, that each of them outlasts the borrow (Rust's implied
// bounds)
static void lifeImplied(INode *type, LifeOrder **order) {
    if (type == NULL)
        return;
    switch (type->tag) {
    case NameUseTag:
    {
        if (!isTypeNode(type))
            return;
        NameUseNode *use = (NameUseNode *)type;
        StructNode *strnode = lifeSlotted(type);
        if (strnode && strnode->lifeparms->order) {
            LifeOrder *sorder = strnode->lifeparms->order;
            for (uint32_t i = 0; i < sorder->count; ++i) {
                int longer = lifeSlotOf(strnode->lifeparms, sorder->pairs[2 * i]);
                int shorter = lifeSlotOf(strnode->lifeparms, sorder->pairs[2 * i + 1]);
                if (longer < 0 || shorter < 0)
                    continue;
                Name *l = lifeSlotName(type, longer);
                Name *s = lifeSlotName(type, shorter);
                if (l && s)
                    lifeImpliedAdd(order, l, s, type);
            }
        }
        if (use->lifeuse && use->lifeuse->typeargs) {
            INode **nodesp;
            uint32_t cnt;
            for (nodesFor(use->lifeuse->typeargs, cnt, nodesp))
                lifeImplied(*nodesp, order);
        }
        return;
    }
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        // A borrow of a value holding lifetimes cannot outlast them: the value
        // lives no longer than any of its borrows, and the borrow no longer
        // than the value. So each lifetime the pointee holds lasts at least as
        // long as the borrow's own. That ''static' outlasts it says nothing.
        RefNode *ref = (RefNode *)type;
        if (itypeGetTypeDcl(ref->region) == borrowRef && !lifeIsFnBorrow(ref)
            && ref->lifename != staticLifeName) {
            LifeSet held;
            lifeSetInit(&held);
            lifeGather(ref->vtexp, 0, &held);
            if (held.unnamed)
                lifeImpliedAdd(order, NULL, ref->lifename, type);
            for (uint32_t i = 0; i < held.cnt; ++i)
                lifeImpliedAdd(order, held.names[i], ref->lifename, type);
            // So does a virtual reference's bound, which what it points at
            // holds: '&<'r Trait + 'a' exists only where ''a' outlasts ''r'
            if (ref->bound && ref->bound != staticLifeName)
                lifeImpliedAdd(order, ref->bound, ref->lifename, type);
        }
        lifeImplied(ref->vtexp, order);
        return;
    }
    case PtrTag:
        lifeImplied(((StarNode *)type)->vtexp, order);
        return;
    case ArrayTag:
        lifeImplied(arrayElemType(type), order);
        return;
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp))
            lifeImplied(*nodesp, order);
        return;
    }
    default:
        return;
    }
}

int lifeSigElides(FnSigNode *sig, INode *rettype) {
    if (sig->lifenamed || rettype == unknownType)
        return 0;
    LifeSet parms, ret;
    lifeSetInit(&parms);
    lifeSetInit(&ret);
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(sig->parms, cnt, nodesp))
        lifeGather(((IExpNode *)*nodesp)->vtype, 0, &parms);
    lifeGather(rettype, 0, &ret);
    return !parms.cnt && !ret.cnt && parms.unnamed && ret.unnamed;
}

static int lifeSigNamesBrand(FnSigNode *sig, Name *name);
static void lifeSigBrandsCheck(FnSigNode *sig);

void lifeSigCheck(FnSigNode *sig) {
    if (sig->lifechecked)
        return;
    sig->lifechecked = 1;
    lifeSigBrandsCheck(sig);
    INode **nodesp;
    uint32_t cnt;
    LifeSet named;
    lifeSetInit(&named);
    for (nodesFor(sig->parms, cnt, nodesp))
        lifeGather(((IExpNode *)*nodesp)->vtype, 0, &named);
    lifeGather(sig->rettype, 0, &named);
    if (named.cnt > 0)
        sig->lifenamed = 1;
    // A parameter that is a virtual reference bounded by ''static' takes only
    // a value holding global borrows, which a call checks (pwStaticArgs)
    for (nodesFor(sig->parms, cnt, nodesp)) {
        if (lifeVirtBound(((IExpNode *)*nodesp)->vtype) == staticLifeName)
            sig->lifestatic = 1;
    }
    // A 'where' clause orders the signature's own lifetimes. A type
    // parameter's bound, ''+T' >= ''a', names T's borrows, which its argument
    // may not hold, and a lifetime of the signature's or ''static'.
    LifeOrder *written = sig->lifeorder;
    if (written) {
        for (uint32_t i = 0; i < written->count; ++i) {
            Name *tparm = lifeBoundParm(written->pairs[2 * i]);
            for (int side = 0; side < 2; ++side) {
                Name *name = written->pairs[2 * i + side];
                if (tparm && (side == 0 || name == staticLifeName))
                    continue;
                // What a bound says (lifeBoundsRelate) names type parameters'
                // borrows and the unnamed lifetime, which no signature names
                if (name == NULL || lifeBoundParm(name))
                    continue;
                if (!lifeSetHas(&named, name) && !lifeSigNamesBrand(sig, name)) {
                    if (tparm)
                        errorMsgNode(written->at[i], ErrorLifetimeUndeclared,
                            "'%s' is named by none of the function's parameters or its result, so a bound on %s cannot be of it.",
                            &name->namestr, &tparm->namestr);
                    else
                        errorMsgNode(written->at[i], ErrorLifetimeUndeclared,
                            "'%s' is named by none of the function's parameters or its result, so its 'where' clause cannot order it.",
                            &name->namestr);
                }
            }
            if (tparm && written->pairs[2 * i + 1] == staticLifeName)
                sig->lifestatic = 1;
        }
    }
    // What its types imply holds wherever it is called: a value of
    // 'Pair['x, 'y]' can exist only where ''x' lasts at least as long as ''y'
    // does, and a borrow '&'a Pair['b]' only where ''b' outlasts ''a'
    LifeOrder *implied = NULL;
    for (nodesFor(sig->parms, cnt, nodesp))
        lifeImplied(((IExpNode *)*nodesp)->vtype, &implied);
    lifeImplied(sig->rettype, &implied);
    if (implied) {
        // A fresh order: the written one may be shared with a clone
        if (written) {
            for (uint32_t i = 0; i < written->count; ++i)
                lifeOrderAdd(implied, written->pairs[2 * i], written->pairs[2 * i + 1], written->at[i]);
        }
        sig->lifeorder = implied;
    }
}

// *********************
// Pointees, ''static'
// *********************

INode *lifePointee(INode *type) {
    INode *typedcl = itypeGetTypeDcl(type);
    if ((typedcl->tag == RefTag || typedcl->tag == ArrayRefTag)
        && itypeGetTypeDcl(((RefNode *)typedcl)->region) == borrowRef)
        return ((RefNode *)typedcl)->vtexp;
    return type;
}

// Is ''static' named anywhere in this type?
static int lifeNamesStatic(INode *type) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case NameUseTag:
    {
        LifeUse *lifeuse = ((NameUseNode *)type)->lifeuse;
        if (lifeuse == NULL)
            return 0;
        for (uint32_t k = 0; lifeuse->names && k < lifeuse->count; ++k) {
            if (lifeuse->names[k] == staticLifeName)
                return 1;
        }
        if (lifeuse->typeargs) {
            INode **nodesp;
            uint32_t cnt;
            for (nodesFor(lifeuse->typeargs, cnt, nodesp)) {
                if (lifeNamesStatic(*nodesp))
                    return 1;
            }
        }
        return 0;
    }
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        return ((RefNode *)type)->lifename == staticLifeName || lifeNamesStatic(((RefNode *)type)->vtexp);
    case PtrTag:
        return lifeNamesStatic(((StarNode *)type)->vtexp);
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (lifeNamesStatic(*nodesp))
                return 1;
        }
        return 0;
    }
    default:
        return 0;
    }
}

int lifeParmStaticInside(INode *parmtype) {
    INode *typedcl = itypeGetTypeDcl(parmtype);
    if (typedcl->tag == RefTag || typedcl->tag == ArrayRefTag || typedcl->tag == VirtRefTag)
        return lifeNamesStatic(((RefNode *)typedcl)->vtexp);
    return lifeNamesStatic(parmtype);
}

int lifeIsStatic(INode *type) {
    INode *typedcl = itypeGetTypeDcl(type);
    return (typedcl->tag == RefTag || typedcl->tag == ArrayRefTag || typedcl->tag == VirtRefTag)
        && ((RefNode *)typedcl)->lifename == staticLifeName;
}

// *********************
// Lifetime bounds
// *********************

int lifeStaticBoundSeen = 0;
int lifeVirtBoundSeen = 0;

Name *lifeBoundName(Name *tparm) {
    char buf[260];
    int len = snprintf(buf, sizeof(buf), "'+%s", &tparm->namestr);
    return nametblFind(buf, (size_t)len);
}

Name *lifeBoundParm(Name *name) {
    if (name == NULL || name->namesz < 3 || (&name->namestr)[0] != '\'' || (&name->namestr)[1] != '+')
        return NULL;
    return nametblFind(&name->namestr + 2, name->namesz - 2);
}

INode *lifeUnbounded(INode *type) {
    if (type == NULL)
        return type;
    LifeSet set;
    lifeSetInit(&set);
    lifeGather(type, 0, &set);
    for (uint32_t i = 0; i < set.cnt; ++i) {
        if (lifeBoundParm(set.names[i]) == NULL)
            return type;
    }
    return set.cnt ? lifeErased(type) : type;
}

static Name *lifeRenamedName(Name *name, Name *to) {
    return lifeIsInvariant(name) ? name : to;
}

INode *lifeRenamed(INode *type, Name *to) {
    if (type == NULL)
        return type;
    switch (type->tag) {
    case NameUseTag:
    {
        if (!isTypeNode(type))
            return type;
        INode *dcl = itypeGetTypeDcl(type);
        if (dcl == NULL || !itypeCarriesEndingBorrow(dcl))
            return lifeErased(type);
        NameUseNode *use = (NameUseNode *)type;
        LifeUse *old = use->lifeuse;
        LifeUse *renamed = memAllocBlk(sizeof(LifeUse));
        renamed->names = NULL;
        renamed->count = 0;
        renamed->typeargs = NULL;
        renamed->at = old ? old->at : NULL;
        renamed->held = to;
        // A struct's own lifetimes, each the bound's but for an invariant one,
        // which stays the brand it is
        StructNode *strnode = dcl->tag == StructTag ? (StructNode *)dcl : NULL;
        if (strnode && strnode->lifeparms && strnode->lifeparms->count) {
            LifeParms *parms = strnode->lifeparms;
            renamed->count = parms->count;
            renamed->names = memAllocBlk(parms->count * sizeof(Name *));
            for (uint32_t k = 0; k < parms->count; ++k) {
                Name *cur = old && old->names && k < old->count ? old->names[k] : NULL;
                renamed->names[k] = lifeIsInvariant(parms->names[k]) ? cur : to;
            }
        }
        if (old && old->typeargs) {
            INode **nodesp;
            uint32_t cnt;
            renamed->typeargs = newNodes(old->typeargs->used);
            for (nodesFor(old->typeargs, cnt, nodesp))
                nodesAdd(&renamed->typeargs, isTypeNode(*nodesp) ? lifeRenamed(*nodesp, to) : *nodesp);
        }
        NameUseNode *copy = memAllocBlk(sizeof(NameUseNode));
        memcpy(copy, type, sizeof(NameUseNode));
        copy->lifeuse = renamed;
        return (INode *)copy;
    }
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        INode *vtexp = ref->vtexp && isTypeNode(ref->vtexp) ? lifeRenamed(ref->vtexp, to) : ref->vtexp;
        RefNode *copy = memAllocBlk(sizeof(RefNode));
        memcpy(copy, ref, sizeof(RefNode));
        // A function's borrow is global whatever is written on it
        if (itypeGetTypeDcl(ref->region) == borrowRef && !lifeIsFnBorrow(ref))
            copy->lifename = lifeRenamedName(ref->lifename, to);
        if (ref->bound)
            copy->bound = to;
        copy->vtexp = vtexp;
        // An argument inferred from a borrow carries the caller's band, which
        // is no lifetime of the instance's: as a written type argument has
        // none, it has none; the name says what it outlasts
        copy->scope = 0;
        return (INode *)copy;
    }
    case PtrTag:
    {
        StarNode *ptr = (StarNode *)type;
        INode *vtexp = lifeRenamed(ptr->vtexp, to);
        if (vtexp == ptr->vtexp)
            return type;
        StarNode *copy = memAllocBlk(sizeof(StarNode));
        memcpy(copy, ptr, sizeof(StarNode));
        copy->vtexp = vtexp;
        return (INode *)copy;
    }
    case TTupleTag:
    {
        TupleNode *tuple = (TupleNode *)type;
        TupleNode *copy = memAllocBlk(sizeof(TupleNode));
        memcpy(copy, tuple, sizeof(TupleNode));
        copy->elems = newNodes(tuple->elems->used);
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(tuple->elems, cnt, nodesp))
            nodesAdd(&copy->elems, lifeRenamed(*nodesp, to));
        return (INode *)copy;
    }
    default:
        return lifeErased(type);
    }
}

int lifeParmBounded(INode *generic, Name *tparm) {
    if (generic == NULL || generic->tag != FnDclTag)
        return 0;
    FnSigNode *sig = (FnSigNode *)((FnDclNode *)generic)->vtype;
    if (sig == NULL || sig->tag != FnSigTag || sig->lifeorder == NULL)
        return 0;
    Name *bound = lifeBoundName(tparm);
    for (uint32_t i = 0; i < sig->lifeorder->count; ++i) {
        if (sig->lifeorder->pairs[2 * i] == bound)
            return 1;
    }
    return 0;
}

int lifeParmStaticBounded(INode *generic, Name *tparm) {
    if (generic == NULL || generic->tag != FnDclTag)
        return 0;
    FnSigNode *sig = (FnSigNode *)((FnDclNode *)generic)->vtype;
    if (sig == NULL || sig->tag != FnSigTag || sig->lifeorder == NULL)
        return 0;
    Name *bound = lifeBoundName(tparm);
    for (uint32_t i = 0; i < sig->lifeorder->count; ++i) {
        if (sig->lifeorder->pairs[2 * i] == bound && sig->lifeorder->pairs[2 * i + 1] == staticLifeName)
            return 1;
    }
    return 0;
}

// Is 'tparm' one of a generic declaration's own type parameters?
static int lifeIsTypeParm(GenericInfo *info, Name *tparm) {
    if (info == NULL || info->parms == NULL)
        return 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(info->parms, cnt, nodesp)) {
        if (((GenVarDclNode *)*nodesp)->namesym == tparm)
            return 1;
    }
    return 0;
}

// What a type written in a bound holds, by the names an instance gives it: a
// type parameter P holds ''+P', a borrow its own name (the unnamed one, NULL,
// where none is written) and what its target holds
typedef struct {
    Name *names[16];
    uint32_t nnames;
    Name *parms[16];
    uint32_t nparms;
} LifeBoundHeld;

static void lifeBoundHeldAdd(Name **list, uint32_t *cnt, Name *name) {
    for (uint32_t i = 0; i < *cnt; ++i) {
        if (list[i] == name)
            return;
    }
    if (*cnt < 16)
        list[(*cnt)++] = name;
}

// The other declaration a method's bound may name the type parameters of: its
// generic type's, or its own
static GenericInfo *lifeBoundOuter;

static void lifeBoundHeldOf(GenericInfo *info, INode *type, LifeBoundHeld *held) {
    if (type == NULL)
        return;
    switch (type->tag) {
    case NameUseTag:
        if (nameUseNames(type, GenVarDclTag)) {
            Name *tparm = ((GenVarDclNode *)nameUseGetDcl((NameUseNode *)type))->namesym;
            if (lifeIsTypeParm(info, tparm) || lifeIsTypeParm(lifeBoundOuter, tparm)) {
                lifeBoundHeldAdd(held->names, &held->nnames, lifeBoundName(tparm));
                lifeBoundHeldAdd(held->parms, &held->nparms, tparm);
            }
        }
        return;
    case FnCallTag:
    {
        FnCallNode *call = (FnCallNode *)type;
        INode **nodesp;
        uint32_t cnt;
        if (call->args) {
            for (nodesFor(call->args, cnt, nodesp))
                lifeBoundHeldOf(info, *nodesp, held);
        }
        return;
    }
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        if (itypeGetTypeDcl(ref->region) == borrowRef && !lifeIsFnBorrow(ref))
            lifeBoundHeldAdd(held->names, &held->nnames, ref->lifename);
        lifeBoundHeldOf(info, ref->vtexp, held);
        return;
    }
    case PtrTag:
        lifeBoundHeldOf(info, ((StarNode *)type)->vtexp, held);
        return;
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp))
            lifeBoundHeldOf(info, *nodesp, held);
        return;
    }
    default:
        return;
    }
}

// The named lifetimes a callable bound's parameter or result holds, added to
// 'held->names': its type parameters' names, and those an instance has already
// written where its generic type's own stood ('T' of 'Option[T]' in the bound
// of 'map')
static void lifeBoundTieNames(GenericInfo *info, INode *type, LifeBoundHeld *held) {
    LifeBoundHeld found;
    memset(&found, 0, sizeof(found));
    lifeBoundHeldOf(info, type, &found);
    for (uint32_t i = 0; i < found.nnames; ++i) {
        if (found.names[i])
            lifeBoundHeldAdd(held->names, &held->nnames, found.names[i]);
    }
    LifeSet set;
    lifeSetInit(&set);
    lifeGather(type, 0, &set);
    for (uint32_t i = 0; i < set.cnt; ++i)
        lifeBoundHeldAdd(held->names, &held->nnames, set.names[i]);
}

static void lifeBoundPairAdd(LifeOrder **order, Name *longer, Name *shorter, INode *at) {
    if (longer == shorter)
        return;
    if (*order == NULL)
        *order = newLifeOrder();
    for (uint32_t i = 0; i < (*order)->count; ++i) {
        if ((*order)->pairs[2 * i] == longer && (*order)->pairs[2 * i + 1] == shorter)
            return;
    }
    lifeOrderAdd(*order, longer, shorter, at);
}

// What a bound says of lifetimes (row 1409, rulings 1a and 1c). The body may
// rely on what the bound's methods let flow, only where the order says so, and
// every caller carries loans by the same order.
// - A trait bound, 'I: Iterator[T]': what I holds is what the trait's arguments
//   hold (''+I' outlasts each lifetime they hold), and what they hold is what
//   I may hold (each type parameter among them, ''+T', outlasts ''+I').
// - A callable bound, 'F: fn(x: T) U': F may keep what it is handed, so T's
//   borrows outlast the unnamed lifetime. F itself is not named (a callable's
//   captures take the name of the reference that reaches them). What U holds of
//   T is a fact of the argument, asked of its own signature once per instance
//   (lifeLendWhere); the bound's signature says U may hold it, so that a
//   function meeting the bound may hand back what an input lends.
static void lifeBoundsRelate(GenericInfo *info, Nodes *where, LifeOrder **order) {
    if (where == NULL || info == NULL)
        return;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(where, cnt, nodesp)) {
        if ((*nodesp)->tag != IsTag)
            continue;
        CastNode *is = (CastNode *)*nodesp;
        if (is->typ == NULL || !nameUseNames(is->exp, GenVarDclTag))
            continue;
        Name *tparm = ((GenVarDclNode *)nameUseGetDcl((NameUseNode *)is->exp))->namesym;
        if (!lifeIsTypeParm(info, tparm))
            continue;
        if (is->typ->tag == FnCallTag) {
            INode *objfn = ((FnCallNode *)is->typ)->objfn;
            INode *tdcl = objfn && isNameUseNode(objfn) ? nameUseGetDcl((NameUseNode *)objfn) : NULL;
            if (tdcl == NULL || tdcl->tag != StructTag || !(tdcl->flags & TraitType)
                || ((StructNode *)tdcl)->genericinfo == NULL)
                continue;
            LifeBoundHeld held;
            memset(&held, 0, sizeof(held));
            lifeBoundHeldOf(info, is->typ, &held);
            for (uint32_t i = 0; i < held.nnames; ++i)
                lifeBoundPairAdd(order, lifeBoundName(tparm), held.names[i], is->exp);
            for (uint32_t i = 0; i < held.nparms; ++i)
                lifeBoundPairAdd(order, lifeBoundName(held.parms[i]), lifeBoundName(tparm), is->exp);
        }
        else if (is->typ->tag == FnSigTag) {
            FnSigNode *bound = (FnSigNode *)is->typ;
            LifeBoundHeld in, out, ties;
            memset(&in, 0, sizeof(in));
            memset(&out, 0, sizeof(out));
            memset(&ties, 0, sizeof(ties));
            INode **parmp;
            uint32_t pcnt;
            for (nodesFor(bound->parms, pcnt, parmp)) {
                lifeBoundHeldOf(info, ((IExpNode *)*parmp)->vtype, &in);
                lifeBoundTieNames(info, ((IExpNode *)*parmp)->vtype, &ties);
            }
            lifeBoundTieNames(info, bound->rettype, &out);
            for (uint32_t i = 0; i < ties.nnames; ++i) {
                for (uint32_t j = 0; j < out.nnames; ++j)
                    lifeBoundPairAdd(&bound->lifeorder, ties.names[i], out.names[j], is->exp);
            }
            for (uint32_t i = 0; i < in.nparms; ++i)
                lifeBoundPairAdd(order, lifeBoundName(in.parms[i]), NULL, is->exp);
        }
    }
}

FnSigNode *lifeBoundSigNamed(FnSigNode *sig) {
    LifeSet ret;
    lifeSetInit(&ret);
    lifeGather(sig->rettype, 0, &ret);
    if (ret.cnt == 0)
        return sig;
    FnSigNode *named = NULL;
    for (uint32_t i = 0; i < sig->parms->used; ++i) {
        VarDclNode *parm = (VarDclNode *)nodesGet(sig->parms, i);
        if (!(parm->flags & FlagBoundTypeParm))
            continue;
        LifeSet set;
        lifeSetInit(&set);
        lifeGather(parm->vtype, 0, &set);
        if (!set.unnamed || set.cnt)
            continue;
        if (named == NULL) {
            named = memAllocBlk(sizeof(FnSigNode));
            memcpy(named, sig, sizeof(FnSigNode));
            named->lifenamed = 1;
            named->parms = newNodes(sig->parms->used);
            INode **nodesp;
            uint32_t cnt;
            for (nodesFor(sig->parms, cnt, nodesp))
                nodesAdd(&named->parms, *nodesp);
            named->lifeorder = NULL;
            LifeOrder *order = sig->lifeorder;
            for (uint32_t k = 0; order && k < order->count; ++k)
                lifeBoundPairAdd(&named->lifeorder, order->pairs[2 * k], order->pairs[2 * k + 1], order->at[k]);
        }
        // A name of its own, so that two such parameters stay apart
        char tparm[16];
        int len = snprintf(tparm, sizeof(tparm), "_%u", i);
        Name *name = lifeBoundName(nametblFind(tparm, (size_t)len));
        VarDclNode *copy = memAllocBlk(sizeof(VarDclNode));
        memcpy(copy, parm, sizeof(VarDclNode));
        copy->vtype = lifeRenamed(parm->vtype, name);
        nodesGet(named->parms, i) = (INode *)copy;
        for (uint32_t j = 0; j < ret.cnt; ++j)
            lifeBoundPairAdd(&named->lifeorder, name, ret.names[j], (INode *)parm);
    }
    return named ? named : sig;
}

// Is this type parameter bounded by a function signature ('F: fn(x: T) U')?
int lifeParmFnBound(INode *generic, Name *tparm) {
    GenericInfo *info = genericGetInfo(generic);
    Nodes *lists[2] = { generic->tag == FnDclTag ? ((FnDclNode *)generic)->where : NULL, info ? info->where : NULL };
    for (int k = 0; k < 2; ++k) {
        INode **nodesp;
        uint32_t cnt;
        if (lists[k] == NULL)
            continue;
        for (nodesFor(lists[k], cnt, nodesp)) {
            if ((*nodesp)->tag != IsTag)
                continue;
            CastNode *is = (CastNode *)*nodesp;
            if (is->typ && is->typ->tag == FnSigTag && nameUseNames(is->exp, GenVarDclTag)
                && ((GenVarDclNode *)nameUseGetDcl((NameUseNode *)is->exp))->namesym == tparm)
                return 1;
        }
    }
    return 0;
}

void lifeBoundsNameRes(FnDclNode *fndcl, INode *owner) {
    FnSigNode *sig = (FnSigNode *)fndcl->vtype;
    if (sig == NULL || sig->tag != FnSigTag)
        return;
    LifeOrder *order = sig->lifeorder;
    uint32_t keep = 0;
    for (uint32_t i = 0; order && i < order->count; ++i) {
        Name *tparm = lifeBoundParm(order->pairs[2 * i]);
        if (tparm && !lifeIsTypeParm(fndcl->genericinfo, tparm)) {
            // A generic type's parameter is the type's instance's, whose
            // methods are made from arguments erased, not renamed
            if (owner && owner->tag == StructTag && lifeIsTypeParm(((StructNode *)owner)->genericinfo, tparm))
                errorMsgNode(order->at[i], ErrorLifetimeBound,
                    "%s is a type parameter of the generic type, and a lifetime bound on one is not built: a generic function's own type parameter takes one.",
                    &tparm->namestr);
            else
                errorMsgNode(order->at[i], ErrorWhereSubject,
                    "%s is not a type parameter of this function, so it takes no lifetime bound.",
                    &tparm->namestr);
            continue;
        }
        order->pairs[2 * keep] = order->pairs[2 * i];
        order->pairs[2 * keep + 1] = order->pairs[2 * i + 1];
        order->at[keep++] = order->at[i];
    }
    if (order)
        order->count = keep;
    // What the bounds say, added after the written ones are checked
    GenericInfo *ownerinfo = owner && owner->tag == StructTag ? ((StructNode *)owner)->genericinfo : NULL;
    lifeBoundOuter = ownerinfo;
    lifeBoundsRelate(fndcl->genericinfo, fndcl->where, &sig->lifeorder);
    if (ownerinfo) {
        lifeBoundOuter = fndcl->genericinfo;
        lifeBoundsRelate(ownerinfo, ownerinfo->where, &sig->lifeorder);
    }
    lifeBoundOuter = NULL;
}


// ---- Row 1409, ruling 1b: whether an item also borrows the cursor ----------
//
// A trait bound ties 'I' to the trait's arguments and nothing else. Whether an
// item also borrows the cursor is a fact of the type argument, asked once per
// instance: the method of the argument that meets each requirement of the trait
// either lends by its receiver's own reference to its result, or does not. When
// it does (a lending cursor, or a chain over one), the instance's order says
// the unnamed lifetime outlasts what the trait's arguments hold. An argument
// whose signature cannot be read is taken to lend: today's tie.
static int lifeArgLends(INode *arg, StructNode *trait) {
    INode *dcl = isTypeNode(arg) ? itypeGetTypeDcl(arg) : NULL;
    if (dcl == NULL || dcl->tag != StructTag)
        return 1;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&trait->nodelist, cnt, nodesp)) {
        if ((*nodesp)->tag != FnDclTag || !((*nodesp)->flags & FlagMethFld) || ((FnDclNode *)*nodesp)->value != NULL)
            continue;
        FnDclNode *meth = genericTraitMethodOf(arg, (FnDclNode *)*nodesp);
        if (meth == NULL)
            return 1;
        FnSigNode *msig = (FnSigNode *)itypeGetTypeDcl(meth->vtype);
        if (msig == NULL || msig->tag != FnSigTag || msig->parms == NULL || msig->parms->used == 0)
            return 1;
        INode *self = nodesGet(msig->parms, 0);
        INode *selftype = ((IExpNode *)self)->vtype;
        if (selftype == NULL || (selftype->tag != RefTag && selftype->tag != ArrayRefTag))
            continue;
        if (lifePartFlows(msig, selftype, LifePartOwn, msig->rettype))
            return 1;
    }
    return 0;
}

// The signature a callable argument is called by, taking 'nparms' parameters,
// and where they start in it: after a '()''s 'self'. NULL where it cannot be
// read.
static FnSigNode *lifeCallableSig(INode *arg, uint32_t nparms, uint32_t *first) {
    *first = 0;
    if (!isTypeNode(arg))
        return NULL;
    FnSigNode *sig = genericFnTypeSig(arg);
    if (sig == NULL) {
        INode *dcl = itypeGetTypeDcl(arg);
        if (dcl == NULL || dcl->tag != StructTag)
            return NULL;
        FnDclNode *meth = genericArityMethodOf(namespaceFind(&((StructNode *)dcl)->namespace, parensName), nparms + 1);
        if (meth == NULL)
            return NULL;
        sig = (FnSigNode *)itypeGetTypeDcl(meth->vtype);
        *first = 1;
    }
    return sig && sig->tag == FnSigTag && sig->parms && sig->parms->used == nparms + *first ? sig : NULL;
}

// Does a callable argument's own '()' lend, by its receiver, to its result?
// Its captures count as well as the closure itself (row 1409, ruling 1c). A
// function reference holds no captures, and lends nothing.
// 'passed': the callable is handed to the call that asks, 'p.map(f)', so a
// borrow it captured is the caller's, and its '()' may hand that back. One kept
// in a value of a generic type (a cursor adapter's 'f') is reached through that
// value's own reference, and only what the reference lends is asked of it.
static int lifeCallableLends(INode *arg, uint32_t wanted, int passed) {
    INode *dcl = isTypeNode(arg) ? itypeGetTypeDcl(arg) : NULL;
    if (dcl == NULL || dcl->tag != StructTag)
        return 0;
    FnDclNode *meth = genericArityMethodOf(namespaceFind(&((StructNode *)dcl)->namespace, parensName), wanted);
    if (meth == NULL)
        return 0;
    FnSigNode *msig = (FnSigNode *)itypeGetTypeDcl(meth->vtype);
    if (msig == NULL || msig->tag != FnSigTag || msig->parms == NULL || msig->parms->used == 0)
        return 1;
    // What the callable's own reference lends. Asked of 'self''s type, whose
    // lifetime a signature may name apart from the parameters', as a closure's
    // does: the declaration's type is what says it
    INode *selftype = ((IExpNode *)nodesGet(msig->parms, 0))->vtype;
    if (lifeIsOwnBorrow(selftype) && lifePartFlows(msig, selftype, LifePartOwn, msig->rettype))
        return 1;
    return passed && lifeHeld(selftype) && lifePartFlows(msig, selftype, LifePartHeld, msig->rettype);
}

// May the result of a callable argument hold what its parameter 'i' of
// 'nparms' lends? Where its signature cannot be read it is taken to.
static int lifeCallableTies(INode *arg, uint32_t nparms, uint32_t i) {
    uint32_t first;
    FnSigNode *msig = lifeCallableSig(arg, nparms, &first);
    if (msig == NULL)
        return 1;
    return lifeFlows(msig, ((IExpNode *)nodesGet(msig->parms, first + i))->vtype, msig->rettype);
}

static void lifeLendWhere(GenericInfo *info, Nodes *where, Nodes *args, int passed, LifeOrder **order) {
    if (info == NULL || where == NULL || args == NULL || info->parms == NULL)
        return;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(where, cnt, nodesp)) {
        if ((*nodesp)->tag != IsTag)
            continue;
        CastNode *is = (CastNode *)*nodesp;
        if (is->typ == NULL || (is->typ->tag != FnCallTag && is->typ->tag != FnSigTag)
            || !nameUseNames(is->exp, GenVarDclTag))
            continue;
        if (is->typ->tag == FnSigTag) {
            // 'F: fn(x: T) U': where F's own signature hands back what an
            // input lends, that input's parameters outlast the result's;
            // where F's own '()' lends to its result, the unnamed lifetime does
            Name *fparm = ((GenVarDclNode *)nameUseGetDcl((NameUseNode *)is->exp))->namesym;
            uint32_t fidx = 0;
            INode **fp;
            uint32_t fcnt;
            for (nodesFor(info->parms, fcnt, fp)) {
                if (((GenVarDclNode *)*fp)->namesym == fparm)
                    break;
                ++fidx;
            }
            FnSigNode *bound = (FnSigNode *)is->typ;
            LifeBoundHeld outnames;
            memset(&outnames, 0, sizeof(outnames));
            lifeBoundTieNames(info, bound->rettype, &outnames);
            if (fidx >= info->parms->used || fidx >= args->used)
                continue;
            INode *callable = nodesGet(args, fidx);
            uint32_t nparms = bound->parms->used;
            for (uint32_t p = 0; p < nparms; ++p) {
                LifeBoundHeld in;
                memset(&in, 0, sizeof(in));
                lifeBoundTieNames(info, ((IExpNode *)nodesGet(bound->parms, p))->vtype, &in);
                if (in.nnames == 0 || !lifeCallableTies(callable, nparms, p))
                    continue;
                for (uint32_t i = 0; i < in.nnames; ++i) {
                    for (uint32_t j = 0; j < outnames.nnames; ++j)
                        lifeBoundPairAdd(order, in.names[i], outnames.names[j], is->exp);
                }
            }
            if (lifeCallableLends(callable, nparms + 1, passed)) {
                for (uint32_t i = 0; i < outnames.nnames; ++i)
                    lifeBoundPairAdd(order, NULL, outnames.names[i], is->exp);
            }
            continue;
        }
        Name *tparm = ((GenVarDclNode *)nameUseGetDcl((NameUseNode *)is->exp))->namesym;
        uint32_t idx = 0;
        INode **pp;
        uint32_t pcnt;
        int found = 0;
        for (nodesFor(info->parms, pcnt, pp)) {
            if (((GenVarDclNode *)*pp)->namesym == tparm) {
                found = 1;
                break;
            }
            ++idx;
        }
        INode *objfn = ((FnCallNode *)is->typ)->objfn;
        INode *tdcl = objfn && isNameUseNode(objfn) ? nameUseGetDcl((NameUseNode *)objfn) : NULL;
        if (!found || idx >= args->used || tdcl == NULL || tdcl->tag != StructTag || !(tdcl->flags & TraitType)
            || ((StructNode *)tdcl)->genericinfo == NULL)
            continue;
        LifeBoundHeld held;
        memset(&held, 0, sizeof(held));
        lifeBoundHeldOf(info, is->typ, &held);
        if (held.nnames == 0 || !lifeArgLends(nodesGet(args, idx), (StructNode *)tdcl))
            continue;
        for (uint32_t i = 0; i < held.nnames; ++i)
            lifeBoundPairAdd(order, NULL, held.names[i], is->exp);
    }
}

void lifeInstanceLend(FnDclNode *fn) {
    FnSigNode *sig = (FnSigNode *)fn->vtype;
    if (sig == NULL || sig->tag != FnSigTag)
        return;
    INode *owner = inodeGetOwner((INode *)fn);
    StructNode *ownerinst = owner && owner->tag == StructTag && ((StructNode *)owner)->instgeneric ? (StructNode *)owner : NULL;
    if (ownerinst == NULL && fn->instgeneric == NULL)
        return;
    // A copy: the order may be shared with the generic's, and with other instances
    LifeOrder *work = newLifeOrder();
    if (sig->lifeorder) {
        for (uint32_t i = 0; i < sig->lifeorder->count; ++i)
            lifeOrderAdd(work, sig->lifeorder->pairs[2 * i], sig->lifeorder->pairs[2 * i + 1], sig->lifeorder->at[i]);
    }
    uint32_t before = work->count;
    GenericInfo *ownerinfo = ownerinst ? ((StructNode *)ownerinst->instgeneric)->genericinfo : NULL;
    GenericInfo *fninfo = fn->instgeneric ? ((FnDclNode *)fn->instgeneric)->genericinfo : NULL;
    lifeBoundOuter = fninfo;
    if (ownerinfo)
        lifeLendWhere(ownerinfo, ownerinfo->where, ownerinst->instargs, 0, &work);
    lifeBoundOuter = ownerinfo;
    if (fninfo)
        lifeLendWhere(fninfo, ((FnDclNode *)fn->instgeneric)->where, fn->instargs, 1, &work);
    lifeBoundOuter = NULL;
    if (work->count != before)
        sig->lifeorder = work;
}

int lifePartStatic(FnSigNode *sig, INode *parm, uint32_t part) {
    if (sig == NULL || !sig->lifestatic)
        return 0;
    LifeSet set;
    lifeSetInit(&set);
    lifePartGather(parm, part, 0, &set);
    if (set.unnamed || set.cnt == 0)
        return 0;
    for (uint32_t i = 0; i < set.cnt; ++i) {
        if (!lifeOrdered(sig->lifeorder, set.names[i], staticLifeName))
            return 0;
    }
    return 1;
}

Name *lifeStaticBoundOf(FnSigNode *sig, INode *parm) {
    if (sig == NULL || !sig->lifestatic)
        return NULL;
    LifeSet set;
    lifeSetInit(&set);
    lifeGather(parm, 0, &set);
    for (uint32_t i = 0; i < set.cnt; ++i) {
        Name *tparm = lifeBoundParm(set.names[i]);
        if (tparm && lifeOrdered(sig->lifeorder, set.names[i], staticLifeName))
            return tparm;
    }
    return NULL;
}

Name *lifeVirtBound(INode *type) {
    if (type == NULL || !isTypeNode(type))
        return NULL;
    INode *dcl = itypeGetTypeDcl(type);
    return dcl && dcl->tag == VirtRefTag ? ((RefNode *)dcl)->bound : NULL;
}

int lifeVirtOutlives(FnSigNode *sig, INode *vreftype, Name *bound) {
    INode *dcl = itypeGetTypeDcl(vreftype);
    if (dcl == NULL || dcl->tag != VirtRefTag)
        return 1;
    RefNode *ref = (RefNode *)dcl;
    return lifeOutlives(sig, ref->bound ? ref->bound : ref->lifename, bound, 0);
}

int lifePartOutlives(FnSigNode *sig, INode *parm, uint32_t part, Name *bound) {
    LifeSet set;
    lifeSetInit(&set);
    lifePartGather(parm, part, 0, &set);
    if (set.unnamed && !lifeOutlives(sig, NULL, bound, 0))
        return 0;
    for (uint32_t i = 0; i < set.cnt; ++i) {
        if (!lifeOutlives(sig, set.names[i], bound, 0))
            return 0;
    }
    return 1;
}

// *********************
// What a signature promises
// *********************

// May a call store a value through this parameter: is it a writable borrowed
// reference to something that can hold a borrow?
static int lifeParmStores(INode *parmtype) {
    RefNode *ref = (RefNode *)itypeGetTypeDcl(parmtype);
    return (ref->tag == RefTag || ref->tag == ArrayRefTag) && itypeGetTypeDcl(ref->region) == borrowRef
        && (permGetFlags(ref->perm) & MayWrite) && itypeCarriesEndingBorrow(ref->vtexp);
}

// The parts a caller lends through a parameter, as LifePart values, into
// 'parts' (room for LifeMaxSlots + 2); their number
static uint32_t lifeParts(INode *parm, uint32_t *parts) {
    uint32_t n = 0;
    if (lifeIsOwnBorrow(parm))
        parts[n++] = LifePartOwn;
    INode *held = lifeHeld(parm);
    if (held) {
        StructNode *strnode = lifeSlotted(held);
        if (strnode) {
            for (uint32_t k = 0; k < strnode->lifeparms->count; ++k)
                parts[n++] = LifePartSlot + k;
        }
        else
            parts[n++] = LifePartHeld;
    }
    return n;
}

// What each digit of a signature's promises says, for comparing two
// signatures one digit at a time (lifeSigMeets)
enum LifePromiseKind {
    LifePromiseParm = 'p',      // a parameter's first: flows (1), ''static' (2), stored through (4)
    LifePromiseFlows = 'f',     // flows (1) or not (0)
    LifePromiseApart = 'a',     // the slots a writable parameter points at named apart (1) or not
};

// A signature's promises as they are written: the digits, and, where asked,
// what each says (LifePromiseKind)
typedef struct {
    char *p;
    char *k;
} LifePromises;

static void lifePromise(LifePromises *out, int digit, char kind) {
    *out->p++ = (char)('0' + digit);
    if (out->k)
        *out->k++ = kind;
}

// Append, for a parameter, whether a value of the type 'to' may hold each of
// its parts: one digit for any, and, where 'detail' asks and it has several,
// one per part
static void lifePromiseParts(LifePromises *out, FnSigNode *sig, INode *parm, INode *to, int anon, int extra,
        char kind, int detail) {
    uint32_t parts[LifeMaxSlots + 2];
    uint32_t n = lifeParts(parm, parts);
    int any = lifeFlowsAs(sig, parm, to, anon);
    lifePromise(out, any + extra, kind);
    if (detail && n > 1) {
        for (uint32_t i = 0; i < n; ++i)
            lifePromise(out, lifePartFlowsAs(sig, parm, parts[i], to, anon), LifePromiseFlows);
    }
}

// What a signature promises about lifetimes, as a string of digits: for each
// parameter, whether the result may hold what it lends (1), whether its
// reference is ''static' (2) and whether a call may store through it (4), and
// after that, with 'detail', for a parameter lending several parts, whether
// the result may hold each; after each parameter a call may store through,
// for every other parameter, whether what it lends may be stored there, as
// for the result, and, with 'detail', whether the slots of the struct it
// points at are named apart. 'anon' reads it as if no lifetime were written.
// A call is checked against nothing else, so two signatures promising the
// same agree. Where 'kinds' is given, it gets what each digit says.
//
// 'recvtype', where given, is the type that stands as the first parameter in
// deciding whether a call may store through it: a requirement's receiver is the
// implementor (lifeSigBrandsAgree reads it the same way), so it is stored
// through where the implementor's is, though a trait's '&mut Self' holds no
// lifetime to say so. What may flow into it is still what the requirement
// writes ('Self' takes in nothing), so a method that stores its parameter does
// not meet one that stores nothing.
static char *lifeSigPromises(FnSigNode *sig, int anon, int detail, char **kinds, INode *recvtype) {
    uint32_t nparms = sig->parms->used;
    size_t size = (nparms + 1) * (nparms + 1) * (LifeMaxSlots + 3) + 1;
    char *promises = memAllocStr(NULL, size);
    LifePromises out = { promises, kinds ? (*kinds = memAllocStr(NULL, size)) : NULL };
    for (uint32_t i = 0; i < nparms; ++i) {
        INode *parmtype = ((IExpNode *)nodesGet(sig->parms, i))->vtype;
        // A call can store only what another parameter lends, so a lone
        // parameter, a cursor's 'self: &mut', is never stored through
        int stores = nparms > 1 && lifeParmStores(i == 0 && recvtype ? recvtype : parmtype);
        lifePromiseParts(&out, sig, parmtype, sig->rettype, anon,
            (!anon && lifeIsStatic(parmtype) ? 2 : 0) + (stores ? 4 : 0), LifePromiseParm, detail);
        if (!stores)
            continue;
        INode *pointee = lifePointee(parmtype);
        for (uint32_t k = 0; k < nparms; ++k) {
            if (k != i)
                lifePromiseParts(&out, sig, ((IExpNode *)nodesGet(sig->parms, k))->vtype, pointee, anon, 0,
                    LifePromiseFlows, detail);
        }
        if (detail && lifeSlotted(pointee))
            lifePromise(&out, anon ? lifeSlotsApart(NULL, pointee) : lifeSlotsApart(sig, pointee), LifePromiseApart);
    }
    *out.p = '\0';
    if (out.k)
        *out.k = '\0';
    return promises;
}

// How many parts each parameter lends, as a string: two signatures whose
// parameters lend alike are compared part by part
static char *lifeSigShape(FnSigNode *sig) {
    uint32_t nparms = sig->parms->used;
    char *shape = memAllocStr(NULL, nparms + 1);
    for (uint32_t i = 0; i < nparms; ++i) {
        uint32_t parts[LifeMaxSlots + 2];
        uint32_t n = lifeParts(((IExpNode *)nodesGet(sig->parms, i))->vtype, parts);
        shape[i] = (char)('0' + n);
    }
    shape[nparms] = '\0';
    return shape;
}

// Two signatures agree where each parameter's lending flows alike. Where
// their parameters lend different parts -- a trait's 'Self', and a struct's
// declaring lifetimes that implements it -- they are compared whole parameter
// by whole parameter: a call through the one lending fewer parts carries an
// argument whole wherever the other carries any part of it, the cautious side.
static int lifeSigBrandsAgree(FnSigNode *a, FnSigNode *b, int recv);

int lifeSigsAgree(FnSigNode *a, FnSigNode *b, int recv) {
    if (!lifeSigBrandsAgree(a, b, recv))
        return 0;
    if (!a->lifenamed && !b->lifenamed)
        return 1;
    if (a->parms->used != b->parms->used)
        return 0;
    INode *recvtype = recv && a->parms->used > 0 ? ((IExpNode *)nodesGet(a->parms, 0))->vtype : NULL;
    int detail = strcmp(lifeSigShape(a), lifeSigShape(b)) == 0;
    return strcmp(lifeSigPromises(a, !a->lifenamed, detail, NULL, NULL), lifeSigPromises(b, !b->lifenamed, detail, NULL, recvtype)) == 0;
}

uint32_t lifeSigMeetsWhy(FnSigNode *impl, FnSigNode *req) {
    if (impl->parms->used != req->parms->used)
        return 0;
    for (uint32_t i = 0; i < impl->parms->used; ++i) {
        INode *iparm = ((IExpNode *)nodesGet(impl->parms, i))->vtype;
        INode *rparm = ((IExpNode *)nodesGet(req->parms, i))->vtype;
        if (lifeFlowsAs(impl, iparm, impl->rettype, !impl->lifenamed)
            && !lifeFlowsAs(req, rparm, req->rettype, !req->lifenamed))
            return i + 1;
    }
    return 0;
}

// A call made through 'req' carries what 'req' says may flow, and is checked
// against what it requires, so an implementation 'impl' meets it where it
// promises at least as much, digit by digit: its result, and what it stores
// through a writable parameter, holds no part 'req''s may not (a result of
// ''static', or of a longer lifetime than 'req''s); a parameter is ''static'
// only where 'req''s is, so it takes any argument 'req''s takes (a shorter
// one than 'req' requires, too); one is stored through where 'req''s is; and
// the slots of a struct one points at are named apart wherever 'req''s are.
int lifeSigMeets(FnSigNode *impl, FnSigNode *req, int recv) {
    // Brands are identities: an implementation promises exactly the
    // requirement's, neither more nor less
    if (!lifeSigBrandsAgree(impl, req, recv))
        return 0;
    if (!impl->lifenamed && !req->lifenamed)
        return 1;
    if (impl->parms->used != req->parms->used)
        return 0;
    INode *recvtype = recv && impl->parms->used > 0 ? ((IExpNode *)nodesGet(impl->parms, 0))->vtype : NULL;
    int detail = strcmp(lifeSigShape(impl), lifeSigShape(req)) == 0;
    char *ikinds, *rkinds;
    char *ip = lifeSigPromises(impl, !impl->lifenamed, detail, &ikinds, NULL);
    char *rp = lifeSigPromises(req, !req->lifenamed, detail, &rkinds, recvtype);
    if (strcmp(ikinds, rkinds) != 0)
        return 0;
    for (size_t i = 0; ip[i]; ++i) {
        int d = ip[i] - '0';
        int r = rp[i] - '0';
        switch (ikinds[i]) {
        case LifePromiseParm:
            if ((d & 4) != (r & 4) || ((d & 2) && !(r & 2)) || ((d & 1) && !(r & 1)))
                return 0;
            break;
        case LifePromiseApart:
            if (d < r)
                return 0;
            break;
        default:
            if (d > r)
                return 0;
            break;
        }
    }
    return 1;
}

char *lifeSigSpell(char *bufp, FnSigNode *sig) {
    if (!sig->lifenamed)
        return bufp;
    char *promises = lifeSigPromises(sig, 0, 1, NULL, NULL);
    if (strcmp(promises, lifeSigPromises(sig, 1, 1, NULL, NULL)) == 0)
        return bufp;
    *bufp++ = 'G';
    size_t len = strlen(promises);
    memcpy(bufp, promises, len);
    bufp += len;
    *bufp++ = '_';
    return bufp;
}

// *********************
// Invariant lifetimes: brands
// *********************

int lifeInvariantSeen = 0;

int lifeIsInvariant(Name *name) {
    return name != NULL && name->namesz >= 2 && (&name->namestr)[0] == '\'' && (&name->namestr)[1] == '=';
}

int lifeIsKey(INode *type) {
    if (type == NULL || !isTypeNode(type))
        return 0;
    INode *dcl = itypeGetTypeDcl(type);
    return dcl != NULL && dcl->tag == RefTag && lifeIsInvariant(((RefNode *)dcl)->lifename);
}

// The brands a type carries, in the order its parts are walked: a NULL
// entry is a place for one that carries none (a struct's invariant lifetime
// its use leaves unnamed)
typedef struct LifeBrands {
    Name *local[16];
    Name **names;
    uint32_t cnt;
    uint32_t cap;
} LifeBrands;

static void lifeBrandsInit(LifeBrands *brands) {
    brands->names = brands->local;
    brands->cnt = 0;
    brands->cap = 16;
}

static void lifeBrandsAdd(LifeBrands *brands, Name *name) {
    if (brands->cnt == brands->cap) {
        Name **grown = memAllocBlk(2 * brands->cap * sizeof(Name *));
        memcpy(grown, brands->names, brands->cnt * sizeof(Name *));
        brands->names = grown;
        brands->cap <<= 1;
    }
    brands->names[brands->cnt++] = name;
}

static int lifeBrandsHas(LifeBrands *brands, Name *name) {
    for (uint32_t i = 0; i < brands->cnt; ++i) {
        if (brands->names[i] == name)
            return 1;
    }
    return 0;
}

static void lifeBrandsOf(INode *type, LifeBrands *brands, int depth);

// A struct's: one per invariant lifetime it declares, as 'use' names it (the
// struct's own names where 'use' is NULL or 'Self'), then its type arguments'
static void lifeBrandsOfStruct(StructNode *strnode, NameUseNode *use, LifeBrands *brands, int depth) {
    LifeParms *parms = strnode->lifeparms;
    if (parms) {
        for (uint32_t k = 0; k < parms->count; ++k) {
            if (lifeIsInvariant(parms->names[k]))
                lifeBrandsAdd(brands, use ? lifeSlotName((INode *)use, k) : parms->names[k]);
        }
    }
    Nodes *typeargs = use && use->lifeuse ? use->lifeuse->typeargs : NULL;
    if (typeargs == NULL)
        typeargs = itypeInstanceTypeArgs((INode *)strnode);
    if (typeargs) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(typeargs, cnt, nodesp))
            lifeBrandsOf(*nodesp, brands, depth + 1);
    }
}

static void lifeBrandsOf(INode *type, LifeBrands *brands, int depth) {
    if (type == NULL || depth > 16)
        return;
    switch (type->tag) {
    case NameUseTag:
    {
        if (!isTypeNode(type))
            return;
        INode *dcl = itypeGetTypeDcl(type);
        if (dcl == NULL)
            return;
        if (dcl->tag == StructTag)
            lifeBrandsOfStruct((StructNode *)dcl, (NameUseNode *)type, brands, depth);
        else if (dcl != type)
            lifeBrandsOf(dcl, brands, depth + 1);
        return;
    }
    case AliasDclTag:
        lifeBrandsOf(((AliasDclNode *)type)->target, brands, depth + 1);
        return;
    case StructTag:
        lifeBrandsOfStruct((StructNode *)type, NULL, brands, depth);
        return;
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        if (lifeIsInvariant(ref->lifename))
            lifeBrandsAdd(brands, ref->lifename);
        if (ref->vtexp && isTypeNode(ref->vtexp))
            lifeBrandsOf(ref->vtexp, brands, depth + 1);
        return;
    }
    // A raw pointer is checked by nothing: it carries no brand, whatever it
    // points at, and a region makes its keys from one (a cast)
    case PtrTag:
        return;
    case ArrayTag:
        lifeBrandsOf(arrayElemType(type), brands, depth + 1);
        return;
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp))
            lifeBrandsOf(*nodesp, brands, depth + 1);
        return;
    }
    default:
        return;
    }
}

int lifeTypeHasBrands(INode *type) {
    if (!lifeInvariantSeen || type == NULL)
        return 0;
    LifeBrands brands;
    lifeBrandsInit(&brands);
    lifeBrandsOf(type, &brands, 0);
    return brands.cnt > 0;
}

// Does one of a signature's types name this invariant lifetime?
static int lifeSigNamesBrand(FnSigNode *sig, Name *name) {
    if (!lifeIsInvariant(name))
        return 0;
    LifeBrands brands;
    lifeBrandsInit(&brands);
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(sig->parms, cnt, nodesp))
        lifeBrandsOf(((IExpNode *)*nodesp)->vtype, &brands, 0);
    lifeBrandsOf(sig->rettype, &brands, 0);
    return lifeBrandsHas(&brands, name);
}

// A struct declaring an invariant lifetime is named with one wherever a
// signature uses it: left unnamed, its keys would be of no brand anything knows
static void lifeSigBrandsCheck(FnSigNode *sig) {
    if (!lifeInvariantSeen)
        return;
    for (uint32_t i = 0; i <= sig->parms->used; ++i) {
        INode *type = i < sig->parms->used ? ((IExpNode *)nodesGet(sig->parms, i))->vtype : sig->rettype;
        LifeBrands brands;
        lifeBrandsInit(&brands);
        lifeBrandsOf(type, &brands, 0);
        if (lifeBrandsHas(&brands, NULL)) {
            errorMsgNode(type, ErrorLifetimeInvariant,
                "A struct declaring an invariant lifetime is named with one in a signature, 'Graph['=a]': unnamed, it would be of no brand anything knows.");
            return;
        }
    }
}

// A signature's brands as a pattern: for each place, the first place naming
// the same brand (one name, or two its 'where' clause equates)
static void lifeSigBrandPattern(FnSigNode *sig, LifeBrands *brands, uint32_t *pattern) {
    for (uint32_t i = 0; i < brands->cnt; ++i) {
        pattern[i] = i;
        Name *name = brands->names[i];
        for (uint32_t j = 0; j < i; ++j) {
            Name *other = brands->names[j];
            if (name == other || (name && other && sig->lifeorder
                && lifeOrdered(sig->lifeorder, name, other) && lifeOrdered(sig->lifeorder, other, name))) {
                pattern[i] = pattern[j];
                break;
            }
        }
    }
}

// Do two signatures say the same of their brands: which of their places carry
// one brand, and which a brand only the result names (minted by a call)? A
// call through the one is checked by what the other promises.
static int lifeSigBrandsAgree(FnSigNode *a, FnSigNode *b, int recv) {
    if (!lifeInvariantSeen)
        return 1;
    LifeBrands ba, bb;
    lifeBrandsInit(&ba);
    lifeBrandsInit(&bb);
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(a->parms, cnt, nodesp))
        lifeBrandsOf(((IExpNode *)*nodesp)->vtype, &ba, 0);
    uint32_t aparms = ba.cnt;
    lifeBrandsOf(a->rettype, &ba, 0);
    for (nodesFor(b->parms, cnt, nodesp)) {
        // A requirement's receiver is the implementor, whatever type the trait
        // spells it as: it carries the implementor's brands, which a trait names
        // none of, so what the requirement's other places name is compared
        // against them
        if (recv && cnt == b->parms->used && a->parms->used > 0)
            lifeBrandsOf(((IExpNode *)nodesGet(a->parms, 0))->vtype, &bb, 0);
        else
            lifeBrandsOf(((IExpNode *)*nodesp)->vtype, &bb, 0);
    }
    uint32_t bparms = bb.cnt;
    lifeBrandsOf(b->rettype, &bb, 0);
    if (ba.cnt == 0 && bb.cnt == 0)
        return 1;
    if (ba.cnt != bb.cnt || aparms != bparms)
        return 0;
    uint32_t *pa = memAllocBlk(ba.cnt * sizeof(uint32_t));
    uint32_t *pb = memAllocBlk(bb.cnt * sizeof(uint32_t));
    lifeSigBrandPattern(a, &ba, pa);
    lifeSigBrandPattern(b, &bb, pb);
    for (uint32_t i = 0; i < ba.cnt; ++i) {
        if (pa[i] != pb[i] || (ba.names[i] == NULL) != (bb.names[i] == NULL))
            return 0;
    }
    return 1;
}

int lifeSigHasBrands(FnSigNode *sig) {
    if (!lifeInvariantSeen)
        return 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(sig->parms, cnt, nodesp)) {
        if (lifeTypeHasBrands(((IExpNode *)*nodesp)->vtype))
            return 1;
    }
    return lifeTypeHasBrands(sig->rettype);
}

// *********************
// Minted brands, and the loops they are minted in
// *********************

// A loop whose body is being checked, inside the one around it
typedef struct LifeLoop {
    INode *loop;
    struct LifeLoop *outer;
} LifeLoop;

// A brand a call or a construction minted: where, and in which loop's pass
typedef struct LifeMint {
    Name *name;
    INode *at;
    LifeLoop *loop;
} LifeMint;

static LifeMint *lifeMints = NULL;
static uint32_t lifeMintCnt = 0;
static uint32_t lifeMintCap = 0;
static uint32_t lifeMintSeq = 0;
static LifeLoop *brandLoop = NULL;

static int lifeIsCanon(Name *name);

static LifeMint *lifeMintOf(Name *name) {
    if (name == NULL)
        return NULL;
    for (uint32_t i = lifeMintCnt; i-- > 0;) {
        if (lifeMints[i].name == name)
            return &lifeMints[i];
    }
    return NULL;
}

// A fresh brand, minted at 'at' for the callee's (or struct's) name 'from':
// spelled ''=a#n', which no source can write, so it is equal to nothing else
static Name *lifeBrandMint(Name *from, INode *at) {
    char buf[128];
    char *base = from && from != unknownBrandName ? &from->namestr : "'=";
    int len = snprintf(buf, sizeof(buf), "%.100s#%u", base, ++lifeMintSeq);
    Name *name = nametblFind(buf, (size_t)len);
    if (lifeMintCnt == lifeMintCap) {
        uint32_t cap = lifeMintCap ? lifeMintCap << 1 : 32;
        LifeMint *grown = memAllocBlk(cap * sizeof(LifeMint));
        if (lifeMintCnt)
            memcpy(grown, lifeMints, lifeMintCnt * sizeof(LifeMint));
        lifeMints = grown;
        lifeMintCap = cap;
    }
    lifeMints[lifeMintCnt].name = name;
    lifeMints[lifeMintCnt].at = at;
    lifeMints[lifeMintCnt].loop = brandLoop;
    ++lifeMintCnt;
    return name;
}

void lifeBrandLoopEnter(INode *loop) {
    LifeLoop *frame = memAllocBlk(sizeof(LifeLoop));
    frame->loop = loop;
    frame->outer = brandLoop;
    brandLoop = frame;
}

void lifeBrandLoopExit() {
    if (brandLoop)
        brandLoop = brandLoop->outer;
}

// Is the loop 'frame' still being checked, around what is checked now?
static int lifeLoopOpen(LifeLoop *frame) {
    for (LifeLoop *open = brandLoop; open; open = open->outer) {
        if (open == frame)
            return 1;
    }
    return 0;
}

// The loop, closed since, whose pass minted this brand, or NULL
static LifeLoop *lifeBrandClosedLoop(Name *name) {
    LifeMint *mint = lifeMintOf(name);
    if (mint == NULL)
        return NULL;
    for (LifeLoop *frame = mint->loop; frame; frame = frame->outer) {
        if (!lifeLoopOpen(frame))
            return frame;
    }
    return NULL;
}

// *********************
// The function being checked, and the bindings of a call
// *********************

// The current function: the names its parameters write, compared by
// identity, and a binding, made once for the whole function, of each other
// name its types write -- its result's, which a call mints -- to the brand
// its body first gives it
typedef struct LifeBrandFn {
    FnSigNode *sig;
    LifeBrands parmnames;
    LifeBrands resultnames;
    Name **from;
    Name **to;
    uint32_t cnt;
    uint32_t cap;
} LifeBrandFn;

struct LifeBind {
    FnSigNode *sig;     // the callee's, for its 'where' clause; NULL for a struct's
    Name **from;
    Name **to;
    uint32_t cnt;
    uint32_t cap;
    uint32_t seq;       // positional: how many brands named so far
    uint32_t useq;      // positional: how many unresolved names met so far
    uint8_t positional; // each brand met is named by its first occurrence (lifeCanonBrands)
    LifeBind *outer;
};

static void lifeBindInit(LifeBind *bind) {
    bind->sig = NULL;
    bind->from = bind->to = NULL;
    bind->cnt = bind->cap = 0;
    bind->seq = 0;
    bind->useq = 0;
    bind->positional = 0;
    bind->outer = NULL;
}

static LifeBrandFn *brandFn = NULL;
static LifeBind *brandBind = NULL;

static void lifePairAdd(Name ***from, Name ***to, uint32_t *cnt, uint32_t *cap, Name *f, Name *t) {
    if (*cnt == *cap) {
        uint32_t newcap = *cap ? *cap << 1 : 8;
        Name **nf = memAllocBlk(newcap * sizeof(Name *));
        Name **nt = memAllocBlk(newcap * sizeof(Name *));
        if (*cnt) {
            memcpy(nf, *from, *cnt * sizeof(Name *));
            memcpy(nt, *to, *cnt * sizeof(Name *));
        }
        *from = nf;
        *to = nt;
        *cap = newcap;
    }
    (*from)[*cnt] = f;
    (*to)[(*cnt)++] = t;
}

static Name *lifePairFind(Name **from, Name **to, uint32_t cnt, Name *f) {
    for (uint32_t i = 0; i < cnt; ++i) {
        if (from[i] == f)
            return to[i];
    }
    return NULL;
}

void lifeBrandFnBegin(FnSigNode *sig, LifeBrandSave *save) {
    save->fn = brandFn;
    save->bind = brandBind;
    save->loop = brandLoop;
    brandBind = NULL;
    brandLoop = NULL;
    brandFn = NULL;
    if (!lifeInvariantSeen || sig == NULL)
        return;
    LifeBrandFn *fn = memAllocBlk(sizeof(LifeBrandFn));
    fn->sig = sig;
    lifeBrandsInit(&fn->parmnames);
    lifeBrandsInit(&fn->resultnames);
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(sig->parms, cnt, nodesp))
        lifeBrandsOf(((IExpNode *)*nodesp)->vtype, &fn->parmnames, 0);
    lifeBrandsOf(sig->rettype, &fn->resultnames, 0);
    fn->from = fn->to = NULL;
    fn->cnt = fn->cap = 0;
    brandFn = fn;
}

void lifeBrandFnEnd(LifeBrandSave *save) {
    brandFn = (LifeBrandFn *)save->fn;
    brandBind = save->bind;
    brandLoop = (LifeLoop *)save->loop;
}

// A brand as the current function knows it: a name bound for the whole
// function stands for the brand bound to it
static Name *lifeBrandResolve(Name *name) {
    if (brandFn && name) {
        Name *to = lifePairFind(brandFn->from, brandFn->to, brandFn->cnt, name);
        if (to)
            return to;
    }
    return name;
}

// Two brands are the same where they are one name, or the current function's
// 'where' clause equates them. The unknown brand is the same as none.
static int lifeBrandSame(Name *a, Name *b) {
    if (a == NULL || b == NULL)
        return a == b;
    a = lifeBrandResolve(a);
    b = lifeBrandResolve(b);
    if (a == unknownBrandName || b == unknownBrandName)
        return 0;
    if (a == b)
        return 1;
    LifeOrder *order = brandFn && brandFn->sig ? brandFn->sig->lifeorder : NULL;
    return order != NULL && lifeOrdered(order, a, b) && lifeOrdered(order, b, a);
}

// May the current function bind this name for itself: one its result writes
// and its parameters do not, the brand a call of it mints?
static int lifeBrandFnBindable(Name *name) {
    return brandFn != NULL && name != NULL && name != unknownBrandName && !lifeIsCanon(name)
        && lifeBrandsHas(&brandFn->resultnames, name)
        && !lifeBrandsHas(&brandFn->parmnames, name)
        && lifePairFind(brandFn->from, brandFn->to, brandFn->cnt, name) == NULL;
}

// Do two brands agree: the same, or one a name of the current function's
// result not yet bound, which is bound to the other here, once for the whole
// function -- the brand its body gives what it returns
static int lifeBrandAgree(Name *a, Name *b) {
    if (a == NULL || b == NULL)
        return a == b;
    a = lifeBrandResolve(a);
    b = lifeBrandResolve(b);
    if (lifeBrandSame(a, b))
        return 1;
    if (a == unknownBrandName || b == unknownBrandName)
        return 0;
    if (lifeBrandFnBindable(a)) {
        lifePairAdd(&brandFn->from, &brandFn->to, &brandFn->cnt, &brandFn->cap, a, b);
        return 1;
    }
    if (lifeBrandFnBindable(b)) {
        lifePairAdd(&brandFn->from, &brandFn->to, &brandFn->cnt, &brandFn->cap, b, a);
        return 1;
    }
    return 0;
}

LifeBind *lifeBindBegin(FnSigNode *sig) {
    LifeBind *bind = memAllocBlk(sizeof(LifeBind));
    lifeBindInit(bind);
    bind->sig = sig;
    bind->outer = brandBind;
    brandBind = bind;
    return bind;
}

void lifeBindEnd(LifeBind *bind) {
    if (brandBind == bind)
        brandBind = bind->outer;
}

// Does the wanted brand 'want' take the given one 'given'? Under a binding, a
// name of the callee's is bound at its first meeting and compared after;
// otherwise as the current function's (lifeBrandFnBindable).
static int lifeBrandMatch(LifeBind *bind, Name *want, Name *given) {
    if (want == NULL || given == NULL)
        return want == given;
    if (bind) {
        Name *bound = lifePairFind(bind->from, bind->to, bind->cnt, want);
        if (bound)
            return lifeBrandAgree(bound, given);
        lifePairAdd(&bind->from, &bind->to, &bind->cnt, &bind->cap, want, lifeBrandResolve(given));
        return 1;
    }
    return lifeBrandAgree(want, given);
}

// How a brand reads in a message
static char *lifeBrandSpell(Name *name, char *buf, size_t size) {
    if (name == NULL) {
        snprintf(buf, size, "no invariant lifetime");
        return buf;
    }
    name = lifeBrandResolve(name);
    LifeMint *mint = lifeMintOf(name);
    if (mint)
        snprintf(buf, size, "the brand minted at %u:%u", mint->at->linenbr,
            (uint32_t)(mint->at->srcp - mint->at->linep) + 1);
    else if (name == unknownBrandName)
        snprintf(buf, size, "a brand not known here");
    else
        snprintf(buf, size, "'%s'", &name->namestr);
    return buf;
}

void lifeKeyAccessError(INode *at, INode *keytype) {
    char buf[96];
    errorMsgNode(at, ErrorKeyAccess,
        "This is a key, of %s: it gives no access on its own. Reach what it names through its arena, 'arena[key]'.",
        lifeBrandSpell(((RefNode *)itypeGetTypeDcl(keytype))->lifename, buf, sizeof(buf)));
}

static void lifeBrandError(INode *at, Name *want, Name *given) {
    char wantbuf[96], givenbuf[96];
    LifeLoop *closed = given ? lifeBrandClosedLoop(lifeBrandResolve(given)) : NULL;
    LifeMint *mint = given ? lifeMintOf(lifeBrandResolve(given)) : NULL;
    if (mint && mint->loop && lifeLoopOpen(mint->loop) && brandBind == NULL && want) {
        // Minted in a loop still open, and stored where a brand from outside
        // its pass is, which a later pass would read
        LifeMint *wmint = want ? lifeMintOf(lifeBrandResolve(want)) : NULL;
        if (wmint == NULL || wmint->loop != mint->loop) {
            errorMsgNode(at, ErrorBrandLoop,
                "This value's brand was minted at %u:%u, in a pass of a loop, and its arena dies with that pass: it may not be kept where a later pass, or the code after the loop, could use it (wanted: %s).",
                mint->at->linenbr, (uint32_t)(mint->at->srcp - mint->at->linep) + 1,
                lifeBrandSpell(want, wantbuf, sizeof(wantbuf)));
            return;
        }
    }
    if (closed) {
        errorMsgNode(at, ErrorBrandLoop,
            "This value's brand was minted in a pass of a loop that has ended, and its arena died with that pass.");
        return;
    }
    if (want == NULL || given == NULL) {
        errorMsgNode(at, ErrorBrand,
            "This value carries %s, and %s is wanted here: an invariant lifetime is neither lost nor gained.",
            lifeBrandSpell(given, givenbuf, sizeof(givenbuf)), lifeBrandSpell(want, wantbuf, sizeof(wantbuf)));
        return;
    }
    if (brandBind)
        errorMsgNode(at, ErrorBrand,
            "This value carries %s, and the call's other values carry %s: a key unlocks only the arena it came from, which carries the same invariant lifetime.",
            lifeBrandSpell(given, givenbuf, sizeof(givenbuf)), lifeBrandSpell(want, wantbuf, sizeof(wantbuf)));
    else
        errorMsgNode(at, ErrorBrand,
            "This value carries %s, and %s is wanted here: one brand never stands for another.",
            lifeBrandSpell(given, givenbuf, sizeof(givenbuf)), lifeBrandSpell(want, wantbuf, sizeof(wantbuf)));
}

int lifeBrandsCoerce(INode *fromtype, INode *totype, INode *at) {
    if (!lifeInvariantSeen || fromtype == NULL || totype == NULL
        || totype == unknownType || totype == noCareType || fromtype == unknownType
        || itypeGetTypeDcl(fromtype) == errorType || itypeGetTypeDcl(totype) == errorType)
        return 1;
    LifeBrands given, want;
    lifeBrandsInit(&given);
    lifeBrandsInit(&want);
    lifeBrandsOf(fromtype, &given, 0);
    lifeBrandsOf(totype, &want, 0);
    if (given.cnt == 0 && want.cnt == 0)
        return 1;
    if (given.cnt != want.cnt) {
        lifeBrandError(at, want.cnt ? want.names[0] : NULL, given.cnt ? given.names[0] : NULL);
        return 0;
    }
    for (uint32_t i = 0; i < want.cnt; ++i) {
        if (!lifeBrandMatch(brandBind, want.names[i], given.names[i])) {
            // Under a binding, what is wanted is the brand bound already
            Name *bound = brandBind && want.names[i]
                ? lifePairFind(brandBind->from, brandBind->to, brandBind->cnt, want.names[i]) : NULL;
            lifeBrandError(at, bound ? bound : want.names[i], given.names[i]);
            return 0;
        }
    }
    return 1;
}

void lifeBindArgs(LifeBind *bind, Nodes *instargs, Nodes *written, INode *at) {
    if (!lifeInvariantSeen || instargs == NULL || written == NULL || instargs->used != written->used)
        return;
    LifeBrands decl, given;
    lifeBrandsInit(&decl);
    lifeBrandsInit(&given);
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(instargs, cnt, nodesp))
        lifeBrandsOf(*nodesp, &decl, 0);
    for (nodesFor(written, cnt, nodesp))
        lifeBrandsOf(*nodesp, &given, 0);
    if (decl.cnt != given.cnt)
        return;
    for (uint32_t i = 0; i < decl.cnt; ++i) {
        if (decl.names[i] == NULL || given.names[i] == NULL)
            continue;
        if (!lifeBrandMatch(bind, decl.names[i], given.names[i])) {
            lifeBrandError(at, lifePairFind(bind->from, bind->to, bind->cnt, decl.names[i]), given.names[i]);
            return;
        }
    }
}

void lifeBindUse(LifeBind *bind, INode *strnode, INode *use, INode *at) {
    if (!lifeInvariantSeen || use == NULL || use == strnode || strnode->tag != StructTag)
        return;
    LifeBrands decl, given;
    lifeBrandsInit(&decl);
    lifeBrandsInit(&given);
    lifeBrandsOfStruct((StructNode *)strnode, NULL, &decl, 0);
    lifeBrandsOf(use, &given, 0);
    if (decl.cnt != given.cnt)
        return;
    for (uint32_t i = 0; i < decl.cnt; ++i) {
        if (decl.names[i] == NULL || given.names[i] == NULL)
            continue;
        if (!lifeBrandMatch(bind, decl.names[i], given.names[i])) {
            lifeBrandError(at, lifePairFind(bind->from, bind->to, bind->cnt, decl.names[i]), given.names[i]);
            return;
        }
    }
}

void lifeBindClose(LifeBind *bind, INode *at) {
    LifeOrder *order = bind->sig ? bind->sig->lifeorder : NULL;
    if (order == NULL)
        return;
    for (uint32_t i = 0; i < order->count; ++i) {
        Name *a = order->pairs[2 * i];
        Name *b = order->pairs[2 * i + 1];
        if (!lifeIsInvariant(a) || !lifeIsInvariant(b) || a == b)
            continue;
        Name *ba = lifePairFind(bind->from, bind->to, bind->cnt, a);
        Name *bb = lifePairFind(bind->from, bind->to, bind->cnt, b);
        if (ba && bb) {
            if (!lifeBrandAgree(ba, bb)) {
                char abuf[96], bbuf[96];
                errorMsgNode(at, ErrorBrand,
                    "This call's 'where %s == %s' wants one brand, and it is given two: %s and %s.",
                    &a->namestr, &b->namestr, lifeBrandSpell(ba, abuf, sizeof(abuf)), lifeBrandSpell(bb, bbuf, sizeof(bbuf)));
                return;
            }
        }
        else if (ba)
            lifePairAdd(&bind->from, &bind->to, &bind->cnt, &bind->cap, b, ba);
        else if (bb)
            lifePairAdd(&bind->from, &bind->to, &bind->cnt, &bind->cap, a, bb);
    }
}

// *********************
// Substitution
// *********************

// The brand a binding gives 'name': the one bound, else a fresh one minted
// at 'mintat' (and bound), else the unknown brand
static Name *lifeCanonName(uint32_t n);
static Name *lifeBrandMap(LifeBind *bind, Name *name, INode *mintat) {
    if (!lifeIsInvariant(name))
        return name;
    if (bind->positional) {
        // A name only the current function's result writes, not yet bound, is
        // unresolved: it is no brand of its own, so it claims no number of the
        // brands'. It is told apart from another unresolved name by a count of
        // its own, so 'Atlas['=t, '=r]' keeps its two names two; brand
        // agreement then binds it, once, to the brand it meets
        Name *canon = lifePairFind(bind->from, bind->to, bind->cnt, name);
        if (canon)
            return canon;
        if (lifeBrandFnBindable(name)) {
            canon = lifeCanonName(++bind->useq);
            lifePairAdd(&bind->from, &bind->to, &bind->cnt, &bind->cap, name, canon);
            return canon;
        }
        // Named by first occurrence: a brand met again has the name it was given
        canon = lifeCanonName(++bind->seq);
        lifePairAdd(&bind->from, &bind->to, &bind->cnt, &bind->cap, name, canon);
        return canon;
    }
    Name *to = lifePairFind(bind->from, bind->to, bind->cnt, name);
    if (to)
        return to;
    to = mintat ? lifeBrandMint(name, mintat) : unknownBrandName;
    lifePairAdd(&bind->from, &bind->to, &bind->cnt, &bind->cap, name, to);
    return to;
}

static INode *lifeBrandSubstAt(INode *type, LifeBind *bind, INode *mintat, int depth);

static INode *lifeBrandSubstStruct(StructNode *strnode, NameUseNode *use, LifeBind *bind, INode *mintat, int depth) {
    LifeParms *parms = strnode->lifeparms;
    int changed = 0;
    Name **names = NULL;
    uint32_t count = 0;
    if (parms && parms->count) {
        count = parms->count;
        names = memAllocBlk(count * sizeof(Name *));
        for (uint32_t k = 0; k < count; ++k) {
            Name *cur = use ? lifeSlotName((INode *)use, k) : parms->names[k];
            names[k] = cur;
            if (lifeIsInvariant(parms->names[k]) && cur) {
                names[k] = lifeBrandMap(bind, cur, mintat);
                if (names[k] != cur)
                    changed = 1;
            }
        }
    }
    Nodes *written = use && use->lifeuse ? use->lifeuse->typeargs : NULL;
    Nodes *typeargs = written ? written : itypeInstanceTypeArgs((INode *)strnode);
    Nodes *newargs = NULL;
    if (typeargs) {
        INode **nodesp;
        uint32_t cnt;
        int argchanged = 0;
        Nodes *substargs = newNodes(typeargs->used);
        for (nodesFor(typeargs, cnt, nodesp)) {
            INode *subst = lifeBrandSubstAt(*nodesp, bind, mintat, depth + 1);
            if (subst != *nodesp)
                argchanged = 1;
            nodesAdd(&substargs, subst);
        }
        if (argchanged) {
            newargs = substargs;
            changed = 1;
        }
    }
    // A declaration names no brands of its own outside its own methods: the
    // copy is always a use naming those bound
    if (use == NULL && (names || typeargs))
        changed = 1;
    if (!changed)
        return use ? (INode *)use : (INode *)strnode;
    NameUseNode *copy = (NameUseNode *)newNameUseFromDclNode((INode *)strnode, use ? (INode *)use : (mintat ? mintat : (INode *)strnode));
    LifeUse *lifeuse = memAllocBlk(sizeof(LifeUse));
    lifeuse->names = names;
    lifeuse->count = (uint16_t)count;
    lifeuse->typeargs = newargs ? newargs : written;
    lifeuse->at = use && use->lifeuse ? use->lifeuse->at : NULL;
    lifeuse->held = use && use->lifeuse ? use->lifeuse->held : NULL;
    copy->lifeuse = lifeuse;
    return (INode *)copy;
}

static INode *lifeBrandSubstAt(INode *type, LifeBind *bind, INode *mintat, int depth) {
    if (type == NULL || depth > 16)
        return type;
    switch (type->tag) {
    case NameUseTag:
    {
        if (!isTypeNode(type))
            return type;
        INode *dcl = itypeGetTypeDcl(type);
        if (dcl == NULL || dcl->tag != StructTag)
            return type;
        return lifeBrandSubstStruct((StructNode *)dcl, (NameUseNode *)type, bind, mintat, depth);
    }
    case StructTag:
        return lifeBrandSubstStruct((StructNode *)type, NULL, bind, mintat, depth);
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        Name *life = lifeBrandMap(bind, ref->lifename, mintat);
        INode *vtexp = ref->vtexp && isTypeNode(ref->vtexp) ? lifeBrandSubstAt(ref->vtexp, bind, mintat, depth + 1) : ref->vtexp;
        if (life == ref->lifename && vtexp == ref->vtexp)
            return type;
        RefNode *copy = memAllocBlk(sizeof(RefNode));
        memcpy(copy, ref, sizeof(RefNode));
        copy->lifename = life;
        copy->vtexp = vtexp;
        // A key's lifetime is no scope: it goes anywhere
        if (lifeIsInvariant(life))
            copy->scope = 0;
        return (INode *)copy;
    }
    case PtrTag:
    {
        // A raw pointer carries no brand (lifeBrandsOf), so it holds no place
        if (bind->positional)
            return type;
        StarNode *ptr = (StarNode *)type;
        INode *vtexp = lifeBrandSubstAt(ptr->vtexp, bind, mintat, depth + 1);
        if (vtexp == ptr->vtexp)
            return type;
        StarNode *copy = memAllocBlk(sizeof(StarNode));
        memcpy(copy, ptr, sizeof(StarNode));
        copy->vtexp = vtexp;
        return (INode *)copy;
    }
    case TTupleTag:
    {
        TupleNode *tuple = (TupleNode *)type;
        INode **nodesp;
        uint32_t cnt;
        int changed = 0;
        Nodes *elems = newNodes(tuple->elems->used);
        for (nodesFor(tuple->elems, cnt, nodesp)) {
            INode *subst = lifeBrandSubstAt(*nodesp, bind, mintat, depth + 1);
            if (subst != *nodesp)
                changed = 1;
            nodesAdd(&elems, subst);
        }
        if (!changed)
            return type;
        TupleNode *copy = memAllocBlk(sizeof(TupleNode));
        memcpy(copy, tuple, sizeof(TupleNode));
        copy->elems = elems;
        return (INode *)copy;
    }
    default:
        return type;
    }
}

INode *lifeBrandSubst(INode *type, LifeBind *bind, INode *mintat) {
    if (!lifeInvariantSeen || bind == NULL)
        return type;
    return lifeBrandSubstAt(type, bind, mintat, 0);
}

INode *lifeBrandField(INode *objtype, INode *fldtype, INode *at) {
    if (!lifeInvariantSeen || objtype == NULL || fldtype == NULL || !lifeTypeHasBrands(fldtype))
        return fldtype;
    INode *dcl = itypeGetTypeDcl(objtype);
    if (dcl == NULL || dcl->tag != StructTag)
        return fldtype;
    // The struct as declared against the use read: a name of the struct's
    // (or an instance's ''=1') bound to the brand the use gives it, and to the
    // unknown brand where the use gives it none, or two
    LifeBrands decl, use;
    lifeBrandsInit(&decl);
    lifeBrandsInit(&use);
    lifeBrandsOfStruct((StructNode *)dcl, NULL, &decl, 0);
    lifeBrandsOf(objtype, &use, 0);
    LifeBind bind;
    lifeBindInit(&bind);
    if (decl.cnt == use.cnt) {
        for (uint32_t i = 0; i < decl.cnt; ++i) {
            Name *name = decl.names[i];
            if (name == NULL)
                continue;
            Name *given = use.names[i] ? lifeBrandResolve(use.names[i]) : unknownBrandName;
            Name *bound = lifePairFind(bind.from, bind.to, bind.cnt, name);
            if (bound == NULL)
                lifePairAdd(&bind.from, &bind.to, &bind.cnt, &bind.cap, name, given);
            else if (bound != given) {
                for (uint32_t b = 0; b < bind.cnt; ++b) {
                    if (bind.from[b] == name)
                        bind.to[b] = unknownBrandName;
                }
            }
        }
    }
    return lifeBrandSubstAt(fldtype, &bind, NULL, 0);
}

static int lifeKeyBorrowAt(INode *type, int depth) {
    if (type == NULL || depth > 16)
        return 0;
    switch (type->tag) {
    case NameUseTag:
    {
        LifeUse *lifeuse = ((NameUseNode *)type)->lifeuse;
        if (lifeuse && lifeuse->typeargs) {
            INode **nodesp;
            uint32_t cnt;
            for (nodesFor(lifeuse->typeargs, cnt, nodesp)) {
                if (lifeKeyBorrowAt(*nodesp, depth + 1))
                    return 1;
            }
        }
        return 0;
    }
    case RefTag:
    {
        RefNode *ref = (RefNode *)type;
        if (lifeIsInvariant(ref->lifename) && itypeCarriesBorrow(ref->vtexp))
            return 1;
        return isTypeNode(ref->vtexp) && lifeKeyBorrowAt(ref->vtexp, depth + 1);
    }
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (lifeKeyBorrowAt(*nodesp, depth + 1))
                return 1;
        }
        return 0;
    }
    default:
        return 0;
    }
}

int lifeKeyBorrow(INode *type, INode *at) {
    if (!lifeInvariantSeen || !lifeKeyBorrowAt(type, 0))
        return 0;
    errorMsgNode(at, ErrorKeyBorrow,
        "This gives a key to a value that holds a borrow: what a key names lives in its arena, which outlives every scope, so it may hold no borrow.");
    return 1;
}

// Is this a brand an instance names its arguments' brands by, ''=1', ''=2'?
static int lifeIsCanon(Name *name) {
    return lifeIsInvariant(name) && name->namesz > 2 && isdigit((unsigned char)(&name->namestr)[2]);
}

static Name *lifeCanonName(uint32_t n) {
    char buf[16];
    int len = snprintf(buf, sizeof(buf), "'=%u", n);
    return nametblFind(buf, (size_t)len);
}

// Each brand the arguments carry is named by its first occurrence, in the
// order the arguments are read: the first brand met ''=1', the next different
// one ''=2', and a brand met again keeps the name it was given. An instance
// is then made at the pattern of equal brands its use has, and is the same
// for every use of that pattern: its places that carry one brand are one in
// it, so a generic whose arguments are related ('IterIndexed[T, I:
// Iterator[T]]') is checked at that relation, not as if each place were
// apart. A brand still equals only itself: two different brands are two
// names, and a use whose pattern differs is another instance.
void lifeCanonBrands(Nodes *args) {
    if (!lifeInvariantSeen || args == NULL)
        return;
    LifeBind map;
    lifeBindInit(&map);
    map.positional = 1;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(args, cnt, nodesp)) {
        if (isTypeNode(*nodesp))
            *nodesp = lifeBrandSubstAt(*nodesp, &map, NULL, 0);
    }
}

// Where a type argument is inferred from a value and a declared type says the
// same, brands apart: may the declared type's brands stand for the value's?
// Only a brand a call minted is taken as the declared one, as an explicit type
// argument would bind it ('Some[&'=a mut Node['=a]](ar.alloc(..))'); any other
// brand that differs is a different brand, and the types stay different.
int lifeBrandsAdopt(INode *inferred, INode *declared) {    if (!lifeInvariantSeen || !isTypeNode(inferred) || !isTypeNode(declared))
        return 0;
    LifeBrands bi, bd;
    lifeBrandsInit(&bi);
    lifeBrandsInit(&bd);
    lifeBrandsOf(inferred, &bi, 0);
    lifeBrandsOf(declared, &bd, 0);
    if (bi.cnt == 0 || bi.cnt != bd.cnt)
        return 0;
    LifeBind bind;
    lifeBindInit(&bind);
    int differs = 0;
    for (uint32_t i = 0; i < bi.cnt; ++i) {
        Name *from = bi.names[i];
        Name *to = bd.names[i];
        if (from == NULL || to == NULL) {
            if (from != to)
                return 0;
            continue;
        }
        Name *bound = lifePairFind(bind.from, bind.to, bind.cnt, from);
        if (bound && bound != to)
            return 0;
        if (from != to) {
            if (lifeMintOf(lifeBrandResolve(from)) == NULL)
                return 0;
            // A declared name the function has already bound to another brand
            // is that brand's: two brands bound apart never match, and this
            // adopts nothing for them (the binding is lifeBrandAgree's, once)
            Name *tobound = lifeBrandResolve(to);
            if (tobound != to && tobound != lifeBrandResolve(from))
                return 0;
            differs = 1;
        }
        if (bound == NULL)
            lifePairAdd(&bind.from, &bind.to, &bind.cnt, &bind.cap, from, to);
    }
    if (!differs)
        return 0;
    INode *subst = lifeBrandSubstAt(inferred, &bind, NULL, 0);
    return subst && itypeIsSame(subst, declared);
}

// A type read off a struct instance's own declaration (a bound's method, as
// genericInferFromBounds reads them) names that instance's brands, numbered
// ''=1', ''=2'..., not those of the use that asks: 'ListIter[Tok['=a]]' holds
// 'Tok['=1]'. Give it the brands the use names instead, by the place each holds
// in the struct's own, so a type inferred from the bound and one inferred from
// the value are in one space (lifeCanonBrands numbers them together). A type
// naming a brand the struct does not hold, or a use that writes none, is
// returned as it was.
INode *lifeBrandsToUse(INode *type, INode *use) {
    if (!lifeInvariantSeen || type == NULL || use == NULL || !isTypeNode(type) || !isNameUseNode(use))
        return type;
    INode *dcl = itypeGetTypeDcl(use);
    if (dcl == NULL || dcl->tag != StructTag || ((NameUseNode *)use)->lifeuse == NULL)
        return type;
    LifeBrands decl, given, held;
    lifeBrandsInit(&decl);
    lifeBrandsInit(&given);
    lifeBrandsInit(&held);
    lifeBrandsOfStruct((StructNode *)dcl, NULL, &decl, 0);
    lifeBrandsOf(use, &given, 0);
    lifeBrandsOf(type, &held, 0);
    if (held.cnt == 0 || decl.cnt != given.cnt)
        return type;
    LifeBind bind;
    lifeBindInit(&bind);
    int differs = 0;
    for (uint32_t i = 0; i < decl.cnt; ++i) {
        if (decl.names[i] == NULL || given.names[i] == NULL)
            continue;
        Name *bound = lifePairFind(bind.from, bind.to, bind.cnt, decl.names[i]);
        if (bound && bound != given.names[i])
            return type;
        if (bound == NULL) {
            // Not one-to-one: unreachable after canonicalization, but it would merge two brands
            // the instance holds apart, and today's refusal is the safe answer
            for (uint32_t k = 0; k < bind.cnt; ++k) {
                if (bind.to[k] == given.names[i])
                    return type;
            }
            lifePairAdd(&bind.from, &bind.to, &bind.cnt, &bind.cap, decl.names[i], given.names[i]);
        }
        if (decl.names[i] != given.names[i])
            differs = 1;
    }
    if (!differs)
        return type;
    for (uint32_t i = 0; i < held.cnt; ++i) {
        if (held.names[i] && lifePairFind(bind.from, bind.to, bind.cnt, held.names[i]) == NULL)
            return type;
    }
    return lifeBrandSubstAt(type, &bind, NULL, 0);
}

int lifeBrandsEqual(INode *a, INode *b) {
    if (!lifeInvariantSeen)
        return 1;
    LifeBrands ba, bb;
    lifeBrandsInit(&ba);
    lifeBrandsInit(&bb);
    lifeBrandsOf(a, &ba, 0);
    lifeBrandsOf(b, &bb, 0);
    if (ba.cnt != bb.cnt)
        return 0;
    for (uint32_t i = 0; i < ba.cnt; ++i) {
        if (ba.names[i] != bb.names[i])
            return 0;
    }
    return 1;
}

int lifeBrandKnown(INode *type, INode *at) {
    if (!lifeInvariantSeen)
        return 1;
    LifeBrands brands;
    lifeBrandsInit(&brands);
    lifeBrandsOf(type, &brands, 0);
    if (brands.cnt == 0)
        return 1;
    LifeBrands result;
    lifeBrandsInit(&result);
    if (brandFn)
        lifeBrandsOf(brandFn->sig->rettype, &result, 0);
    for (uint32_t i = 0; i < brands.cnt; ++i) {
        Name *name = brands.names[i];
        if (name == NULL || lifeIsCanon(name) || lifeMintOf(name))
            continue;
        if (brandFn && (lifeBrandsHas(&brandFn->parmnames, name) || lifeBrandsHas(&result, name)))
            continue;
        errorMsgNode(at, ErrorLifetimeInvariant,
            "'%s' is named by none of the function's parameters or its result: a body names only the invariant lifetimes its signature does.",
            &name->namestr);
        return 0;
    }
    return 1;
}

void lifeBrandBreaks(INode *blk, Nodes *breaks) {
    if (!lifeInvariantSeen || breaks == NULL)
        return;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(breaks, cnt, nodesp)) {
        INode *exp = ((BreakRetNode *)*nodesp)->exp;
        if (exp == NULL || !isExpNode(exp))
            continue;
        LifeBrands brands;
        lifeBrandsInit(&brands);
        lifeBrandsOf(((IExpNode *)exp)->vtype, &brands, 0);
        for (uint32_t i = 0; i < brands.cnt; ++i) {
            Name *name = lifeBrandResolve(brands.names[i]);
            LifeMint *mint = lifeMintOf(name);
            if (name && lifeBrandClosedLoop(name)) {
                errorMsgNode(exp, ErrorBrandLoop,
                    "This value's brand was minted at %u:%u, in a pass of a loop this 'break' leaves, and its arena dies with that pass: it may not be carried out of the loop.",
                    mint->at->linenbr, (uint32_t)(mint->at->srcp - mint->at->linep) + 1);
                break;
            }
        }
    }
}
