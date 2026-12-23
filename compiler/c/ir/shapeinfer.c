/** Which types change shape, read from their methods
 *
 * shapeinfer.h says what the compiler takes a shape-changing type to be. This is
 * how it reads that from the typed bodies of a type's methods, and when.
 *
 * - siAsk asks of one function, in one of four modes (SiMode), whether its body
 *   (transitively) writes storage through one of its parameters (siParamWrites:
 *   what makes a type shape-changing), writes any field of what a parameter points
 *   at, or reshapes a value of a collection type that is not its own local, through
 *   a parameter or a global or only through a global. The last three are what
 *   reshape.h asks of a call (shapeParamReshapes, shapeTypeReshapes). It is
 *   memoised; a function in the middle of being asked about, reached again by a
 *   recursion, answers no, and an answer that leaned on such a guess is not kept.
 * - siInferStruct combines the answers over a type's methods.
 * - siSettle caches the answer on the type, asking for the bodies it reads to be
 *   type checked first where the caller is outside any loan walk.
 * - The queue of loan walks that had to wait for an answer, run at the end of type
 *   check, and the check of the types that declare 'ShapeChanging'.
 *
 * Every answer is yes, no, or not yet: a body that is not type checked yet (it is
 * suspended further up the stack, waiting on a name it demanded) can neither
 * confirm nor rule out a write. A write found elsewhere is yes whatever else is
 * not yet known.
 *
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "ir.h"
#include "../shared/timer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum SiAnswer {
    SiNo,
    SiYes,
    SiPending
};

// ---- What a type holds that a write could free -------------------------------

#define SiSeenCap 64
typedef struct {
    INode *seen[SiSeenCap];
    int nseen;
} SiSeen;

// Does a value of this type hold storage it owns: a raw pointer, or an owning
// reference (an owner's drop frees what it points at), by containment? A borrow
// holds none. Replacing such a value, or writing it, ends the life of that storage
static int siHoldsStorage(INode *type, SiSeen *seen) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? siHoldsStorage(itypeGetTypeDcl(type), seen) : 0;
    case AliasDclTag:
        return siHoldsStorage(((AliasDclNode *)type)->target, seen);
    case PtrTag:
        return 1;
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        return ref->region != NULL && regionIsOwning(ref->region);
    }
    case ArrayTag:
        return siHoldsStorage(arrayElemType(type), seen);
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (siHoldsStorage(*nodesp, seen))
                return 1;
        }
        return 0;
    }
    case StructTag:
    {
        for (int i = 0; i < seen->nseen; ++i) {
            if (seen->seen[i] == type)
                return 0;
        }
        if (seen->nseen >= SiSeenCap)
            return 1;       // too large a type graph to say: taken as holding some
        seen->seen[seen->nseen++] = type;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&((StructNode *)type)->fields, cnt, nodesp)) {
            if (!((*nodesp)->flags & IsTagField) && siHoldsStorage(((IExpNode *)*nodesp)->vtype, seen))
                return 1;
        }
        if (((StructNode *)type)->derived) {
            for (nodesFor(((StructNode *)type)->derived, cnt, nodesp)) {
                if (siHoldsStorage(*nodesp, seen))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

static int siTypeHoldsStorage(INode *type) {
    SiSeen seen;
    seen.nseen = 0;
    return siHoldsStorage(type, &seen);
}

static int siSettle(StructNode *st, int demand);

// Set while a type is asked to keep the shape of what a caller borrows (skAsk): the trait has a
// method whose result is a borrow tied to its receiver, so the receiver's own state is what a
// caller may hold a borrow into, through a name the call reaches the value by (a reference of
// the trait), and what the value's methods reshape of it is shared with that caller. A store of
// a field there reshapes only if the place stored over changes shape (siStoredShaping)
static int skOwnShared = 0;

// Is this type, or does it hold by value or through an owning reference ('Uni', 'Rc'), a type that
// changes shape (a String, a List, a struct holding one)? Storing over a place of it frees storage a
// borrow may point into. A number, a bool, a raw pointer or a borrowed reference is not (what a
// pointer or borrow points at is not owned here). An answer not settled yet counts as yes. With
// 'owners', an owning reference counts whatever it points at: the store frees that too
static int siStoredShaping(INode *type, int depth, int owners) {
    if (type == NULL || depth > 8)
        return type != NULL;        // too deep to follow: taken as holding one
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? siStoredShaping(itypeGetTypeDcl(type), depth + 1, owners) : 0;
    case AliasDclTag:
        return siStoredShaping(((AliasDclNode *)type)->target, depth + 1, owners);
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        return ref->region != NULL && regionIsOwning(ref->region)
            && (owners || siStoredShaping(ref->vtexp, depth + 1, owners));
    }
    case ArrayTag:
        return siStoredShaping(arrayElemType(type), depth + 1, owners);
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (siStoredShaping(*nodesp, depth + 1, owners))
                return 1;
        }
        return 0;
    }
    case StructTag:
    {
        StructNode *st = (StructNode *)type;
        if (siSettle(st, 0) != SiNo)
            return 1;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&st->fields, cnt, nodesp)) {
            if (!((*nodesp)->flags & IsTagField) && siStoredShaping(((IExpNode *)*nodesp)->vtype, depth + 1, owners))
                return 1;
        }
        if (st->derived) {
            for (nodesFor(st->derived, cnt, nodesp)) {
                if (siStoredShaping(*nodesp, depth + 1, owners))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

// The same question for other passes: a store over a place of this type frees storage a borrow may
// point into (flowpath.c's pwStoreOverField asks it of the stored place's type)
int shapeStoredShaping(INode *type) {
    return siStoredShaping(type, 0, 0);
}

// ---- Places ----------------------------------------------------------------

VarDclNode *siNamedVar(INode *node) {
    if (!(isNameUseNode(node) && isExpNode(node)))
        return NULL;
    INode *dcl = ((NameUseNode *)node)->dclnode;
    return dcl && dcl->tag == VarDclTag ? (VarDclNode *)dcl : NULL;
}

#define SiTaintMax 16
#define SiAliasMax 8
#define SiHeldMax 4

// What is asked of one function's body, in one of four modes. The first is
// whether it writes storage through parameter 'parm' (what it points at, when it
// is a reference): what makes a type shape-changing. The second is whether it
// writes any field of what the parameter points at (reshape.h: layer 2 of the
// check of a call). The last two ask of a function with no parameter in mind
// whether it reshapes a value of the collection type 'cont' that is not its own
// local, through a parameter or not (SiModeType), or only through something that
// is no parameter of its own, a global (SiModeOut).
enum SiMode {
    SiModeStorage,
    SiModeField,
    SiModeType,
    SiModeOut,
    // SiModeType and SiModeOut, for a borrow into a 'var' global (shapeTypeWritesGlobal): a call
    // that could run any code (through a virtual reference or a function pointer) is taken to write
    // any global, whatever it is handed
    SiModeTypeG,
    SiModeOutG,
    // Does the function, or one it calls, name a global that reaches 'cont', so that it may
    // come by a value of one without being handed it (siFromGlobal)
    SiModeNames,
    // Asked of '+ ShapeKeeping': does the function, or one it calls, write through or drop a
    // virtual reference it holds (siHeldWalk)
    SiModeHeld,
    // SiModeOut for a call handed a borrow of another module's global (reshapeCallWritesGlobalByName):
    // a store through the callee's own parameter, or the death of what it held, is checked in the
    // callee's own body against its signature, so only what that body cannot see counts: a global
    // written by name, or code it cannot see (a virtual call, a function value, an extern handed a
    // callable)
    SiModeOutN
};
#define SiOwnKey 0x10   // a bit of the memo's mode, not a mode: asked under skOwnShared
#define SiGlobalMax 64

typedef struct {
    int mode;               // SiMode, SiModeTypeG and SiModeOutG as SiModeType and SiModeOut
    int opaque;             // asked in one of those: a call into unknown code is taken to write a global
    int opaquecalls;        // opaque, or SiModeOutN: a call into unknown code counts (stores and deaths through parameters count only when opaque)
    int own;                // asked under skOwnShared: a store counts only over a place that changes shape
    INode *cont;            // type modes: the collection's type
    VarDclNode *parm;       // the parameter whose pointee is asked about
    int isref;              // it is a reference: a write through it reaches the caller's value
    INode *pointee;         // then, the type it points at
    int hit;                // a write found
    INode *hitnode;         // the node of this body that made it (a message names it)
    int pending;            // a body that could settle it is not type checked yet
    VarDclNode *taint[SiTaintMax];  // locals holding a copy of storage read from the parameter's pointee
    int ntaint;
    VarDclNode *alias[SiAliasMax];  // locals holding a reference to a place of the parameter's pointee
    int nalias;
    // SiModeField: an element read out of the storage (readRaw) into a local, which
    // leaves it unless the local is only written back (writeRaw), as a swap does
    VarDclNode *held[SiHeldMax];
    int heldwrites[SiHeldMax];
    int helduses[SiHeldMax];
    int nheld;
    INode *consumed[SiHeldMax];     // readRaw calls whose result is written back in place
    int nconsumed;
    // SiModeOut: the locals that may hold a global's value, or a way to one (siFromGlobal).
    // Past the room for them, every local is taken to
    VarDclNode *fromglobal[SiGlobalMax];
    int nfromglobal;
    int allfromglobal;
    int deathrooted;        // SiModeOut: the value dying may have come from a global
    int releasesknown;      // The function's own releases are read from flow (VarLendReleased)
    struct SiHeldWalk *heldwalk;    // SiModeHeld
} SiCtx;

// Is this variable the parameter, or a local that holds a reference to a place of
// what the parameter points at? In SiModeOut, which asks of no parameter: a global
// (or a static), or a local holding a reference to a place of one
static int siIsRoot(SiCtx *c, VarDclNode *var) {
    if (var == NULL)
        return 0;
    if (var == c->parm)
        return 1;
    if (c->mode == SiModeOut && (var->scope == 0 || (var->flags & FlagStatic)))
        return 1;
    for (int i = 0; i < c->nalias; ++i) {
        if (c->alias[i] == var)
            return 1;
    }
    return 0;
}

// Is 'e' a place inside what the parameter points at, reached by field steps and
// by-value array elements alone, or the parameter itself?
static int siRooted(INode *e, SiCtx *c) {
    for (;;) {
        switch (e->tag) {
        case CastTag:
            if (e->flags & FlagConvert)
                return 0;
            e = ((CastNode *)e)->exp;
            continue;
        case BorrowTag:
        case ArrayBorrowTag:
            e = ((RefNode *)e)->vtexp;
            continue;
        case DerefTag:
        {
            INode *in = ((StarNode *)e)->vtexp;
            while (in->tag == CastTag && !(in->flags & FlagConvert))
                in = ((CastNode *)in)->exp;
            return siIsRoot(c, siNamedVar(in));
        }
        case FldAccessTag:
            e = ((FnCallNode *)e)->objfn;
            continue;
        case ArrIndexTag:
        {
            INode *obj = ((FnCallNode *)e)->objfn;
            INode *ot = iexpGetTypeDcl(obj);
            // An array reached through a reference ('a[i]' of 'a: &mut Array[T, N]'): the element is
            // in the pointee, as a field of a reference to a struct is
            if (ot->tag == RefTag && ((RefNode *)ot)->vtexp != NULL) {
                INode *pt = itypeGetTypeDcl(((RefNode *)ot)->vtexp);
                if (pt != NULL && pt->tag == ArrayTag) {
                    while (obj->tag == CastTag && !(obj->flags & FlagConvert))
                        obj = ((CastNode *)obj)->exp;
                    return siIsRoot(c, siNamedVar(obj));
                }
            }
            if (ot->tag != ArrayTag)
                return 0;
            e = obj;
            continue;
        }
        default:
            return siIsRoot(c, siNamedVar(e));
        }
    }
}

// ---- Reading a body ---------------------------------------------------------

static int siVisitNodes(Nodes *nodes, SiVisitFn fn, void *ctx) {
    if (nodes == NULL)
        return 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(nodes, cnt, nodesp)) {
        if (siVisit(*nodesp, fn, ctx))
            return 1;
    }
    return 0;
}

// Every node of an expression tree, each before what it holds, as the tree
// check (checktree.c) reaches them. 'fn' answering nonzero stops the walk.
int siVisit(INode *node, SiVisitFn fn, void *ctx) {
    if (node == NULL)
        return 0;
    if (fn(node, ctx))
        return 1;
    switch (node->tag) {
    case BlockTag:
        return siVisitNodes(((BlockNode *)node)->stmts, fn, ctx);
    case IfTag:
        return siVisitNodes(((IfNode *)node)->condblk, fn, ctx);
    case BreakTag:
    case ContinueTag:
    case BlockRetTag:
    case ReturnTag:
        return siVisit(((BreakRetNode *)node)->exp, fn, ctx);
    case VarDclTag:
        return siVisit(((VarDclNode *)node)->value, fn, ctx);
    case AssignTag:
        return siVisit(((AssignNode *)node)->lval, fn, ctx) || siVisit(((AssignNode *)node)->rval, fn, ctx);
    case SwapTag:
        return siVisit(((SwapNode *)node)->lval, fn, ctx) || siVisit(((SwapNode *)node)->rval, fn, ctx);
    case VTupleTag:
        return siVisitNodes(((TupleNode *)node)->elems, fn, ctx);
    case ArrayLitTag:
        return siVisitNodes(((ArrayNode *)node)->elems, fn, ctx);
    case FnCallTag:
    case ArrIndexTag:
    case FldAccessTag:
    case TypeLitTag:
        return siVisit(((FnCallNode *)node)->objfn, fn, ctx) || siVisitNodes(((FnCallNode *)node)->args, fn, ctx);
    case CastTag:
    case IsTag:
        return siVisit(((CastNode *)node)->exp, fn, ctx);
    case DerefTag:
        return siVisit(((StarNode *)node)->vtexp, fn, ctx);
    case BorrowTag:
    case ArrayBorrowTag:
    case AllocateTag:
        return siVisit(((RefNode *)node)->vtexp, fn, ctx);
    case NotLogicTag:
        return siVisit(((LogicNode *)node)->lexp, fn, ctx);
    case DestructTag:
        return siVisit(((DestructNode *)node)->exp, fn, ctx);
    case OrLogicTag:
    case AndLogicTag:
        return siVisit(((LogicNode *)node)->lexp, fn, ctx) || siVisit(((LogicNode *)node)->rexp, fn, ctx);
    case AwaitTag:
        return siVisit(((AwaitNode *)node)->exp, fn, ctx);
    case YieldTag:
        return siVisit(((YieldNode *)node)->exp, fn, ctx);
    case NamedValTag:
        return siVisit(((NamedValNode *)node)->val, fn, ctx);
    case OfEntryTag:
    case FillEntryTag:
    case PairEntryTag:
    case EachEntryTag:
    case YieldEntryTag:
        return siVisit(((EntryNode *)node)->first, fn, ctx) || siVisit(((EntryNode *)node)->val, fn, ctx);
    case RefCountTag:
        return siVisit(((RefCountNode *)node)->exp, fn, ctx);
    case HollowTag:
        return siVisit(((HollowNode *)node)->exp, fn, ctx);
    case DropFlagTag:
        return siVisit(((DropFlagNode *)node)->release, fn, ctx);
    case TempTag:
        return siVisit(((TempNode *)node)->exp, fn, ctx);
    default:
        return 0;
    }
}

// ---- Does a function write storage through one of its parameters? -------------

// Can the compiler read what this function does: it has a body here, which is a
// call of this very function and not of one of a trait's (a virtual call)? An enum is
// marked 'TraitType' too. A method whose receiver names the enum (Option.unwrap) is one
// function over the whole enum, not dispatched, so it is read. One with a 'self &'
// receiver is copied into each variant and dispatched by tag, and a variant may override
// it: it stays unreadable, as a trait's is (sound, without a union of the copies)
int siVisible(FnDclNode *fn) {
    if (fn == NULL || fn->genericinfo != NULL || (fn->flags & FlagExtern) || (fn->dclinfo.facts & DclIntrinsic)
        || fn->value == NULL || fn->value->tag != BlockTag)
        return 0;
    INode *owner = inodeGetOwner((INode *)fn);
    if (owner && owner->tag == StructTag && (owner->flags & TraitType) && (owner->flags & EnumType))
        return structIsWholeEnumMethod((INode *)fn);
    return !(owner && owner->tag == StructTag && (owner->flags & TraitType));
}

int siBodyReady(FnDclNode *fn) {
    // An imported actor's method is checked when first read (fnbody.h). Not during a flow
    // walk or a layout: the answer is then 'not yet', and the walk that waits asks again
    if (fnBodyImportedUnchecked(fn) && !fnBodyFlowing && !structLayoutInFlight())
        fnBodyDemand(fn);
    return (fn->dclinfo.facts & DclBodyTyped) != 0;
}

static int siParamWrites(FnDclNode *fn, uint32_t k);

static int siTainted(SiCtx *c, VarDclNode *var) {
    for (int i = 0; i < c->ntaint; ++i) {
        if (c->taint[i] == var)
            return 1;
    }
    return 0;
}

// Does this expression read storage out of the parameter's pointee, or out of a
// local that holds a copy of it: a pointer, or a value holding one?
static int siReadsStorage(INode *e, SiCtx *c) {
    if (e == NULL)
        return 0;
    if (siRooted(e, c)) {
        INode *t = iexpGetTypeDcl(e);
        return t != NULL && siTypeHoldsStorage(t);
    }
    VarDclNode *var = siNamedVar(e);
    if (var != NULL)
        return siTainted(c, var);
    switch (e->tag) {
    case CastTag:
        return siReadsStorage(((CastNode *)e)->exp, c);
    case BorrowTag:
    case ArrayBorrowTag:
        return siReadsStorage(((RefNode *)e)->vtexp, c);
    case DerefTag:
        return siReadsStorage(((StarNode *)e)->vtexp, c);
    case FldAccessTag:
        return siReadsStorage(((FnCallNode *)e)->objfn, c);
    case FnCallTag:
    case ArrIndexTag:
    {
        FnCallNode *call = (FnCallNode *)e;
        INode **argsp;
        uint32_t cnt;
        if (siReadsStorage(call->objfn, c))
            return 1;
        if (call->args) {
            for (nodesFor(call->args, cnt, argsp)) {
                if (siReadsStorage(*argsp, c))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

// Does a write to this place write storage of the parameter's pointee: a place in
// it, or all of it, that holds storage? A '_' target is no place: it takes its
// value and drops it (assignIsAnon), and, naming nothing, has no type to ask
static int siWriteHits(INode *lval, SiCtx *c) {
    if (!c->isref || assignIsAnon(lval))
        return 0;
    if (lval->tag == VTupleTag) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)lval)->elems, cnt, nodesp)) {
            if (siWriteHits(*nodesp, c))
                return 1;
        }
        return 0;
    }
    // An element of a collection the parameter's pointee holds, replaced through the collection's
    // index method ('r.items[0] = s', a store over what the call lent): the old element is
    // finalized in place, freeing what it owned, so it writes storage as a field would
    // (a scalar element stays free: both modes ask siTypeHoldsStorage of the element, the field mode,
    // which a caller's call check asks of a callee's parameter, included. An element that is an enum
    // holding no storage ('Option[i64]'), overwritten in place, is no reshape either)
    INode *place = lval;
    int element = 0;
    if (c->mode == SiModeStorage || c->mode == SiModeField) {
        INode *under = place->tag == DerefTag ? ((StarNode *)place)->vtexp : NULL;
        while (under && under->tag == CastTag && !(under->flags & FlagConvert))
            under = ((CastNode *)under)->exp;
        if (under && under->tag == FnCallTag && ((FnCallNode *)under)->args && ((FnCallNode *)under)->args->used > 0) {
            place = nodesGet(((FnCallNode *)under)->args, 0);
            element = 1;
        }
    }
    if (!siRooted(place, c))
        return 0;
    if (element && c->mode == SiModeField) {
        INode *et = iexpGetTypeDcl(lval);
        return et != NULL && siTypeHoldsStorage(et);
    }
    // Asked of an enum (a method taking it by reference): only storing over the whole
    // value reshapes it. A common field, or a field of a variant, is written within the
    // variant
    if (c->mode == SiModeField && reshapeIsSum(c->pointee))
        return iexpGetTypeDcl(lval) == c->pointee;
    if (c->mode == SiModeField)
        return 1;
    INode *t = iexpGetTypeDcl(lval);
    return t != NULL && siTypeHoldsStorage(t);
}

// ---- What a global gives, in SiModeOut ----------------------------------------
//
// A function handed nothing that reaches the collection's type comes by a value of it
// that others hold only from a global: by the global's name, or by a value that came from
// one -- an owner copied out ('let t = cur', a pattern's binding of 'match cur'), or what
// a call that names a global answers ('cur()'). A store through any of those is a store
// into what the global holds, as one spelled from its name is

static int siAsk(FnDclNode *fn, uint32_t k, int mode, INode *cont);

// Does a value of this type hold, own or point at one of the collection's type?
static int siReachesCont(INode *type, INode *cont) {
    return type != NULL && (itypeGetTypeDcl(type) == cont || reshapeReach(type, cont, 0) != 0);
}

static int siIsGlobalVar(VarDclNode *var) {
    return var->scope == 0 || (var->flags & FlagStatic);
}

static int siHeldFromGlobal(SiCtx *c, VarDclNode *var) {
    if (c->allfromglobal)
        return var->scope > 0;
    for (int i = 0; i < c->nfromglobal; ++i) {
        if (c->fromglobal[i] == var)
            return 1;
    }
    return 0;
}

static FnDclNode *siCalleeOf(FnCallNode *call) {
    INode *fnn = call->objfn;
    return isNameUseNode(fnn) && ((NameUseNode *)fnn)->dclnode && ((NameUseNode *)fnn)->dclnode->tag == FnDclTag
        ? (FnDclNode *)((NameUseNode *)fnn)->dclnode : NULL;
}

// Does the call itself bring a global's value, whatever it is handed: its callee, or what
// that calls, names a global reaching the type, or is code that cannot be read and answers
// a value that reaches it
static int siCallNames(FnCallNode *call, SiCtx *c) {
    FnDclNode *callee = siCalleeOf(call);
    if (callee && ((callee->dclinfo.facts & DclIntrinsic) || (callee->value && callee->value->tag == IntrinsicTag)
            || fnDclIsInit(callee)))
        return 0;
    if ((call->flags & FlagVDisp) || !siVisible(callee))
        return siReachesCont(call->vtype, c->cont);
    int answer = siAsk(callee, 0, SiModeNames, c->cont);
    if (answer == SiPending)
        c->pending = 1;
    return answer == SiYes;
}

static int siGlobalNode(INode *node, void *vc) {
    SiCtx *c = (SiCtx *)vc;
    if (node->tag == FnCallTag)
        return siCallNames((FnCallNode *)node, c);
    VarDclNode *var = siNamedVar(node);
    if (var == NULL)
        return 0;
    if (siIsGlobalVar(var))
        return siReachesCont(((IExpNode *)node)->vtype, c->cont);
    // A local holds a global's value only by a way to it (a reference, an owner, a virtual
    // reference): a value of the type it holds itself is a copy, and its own
    return siHeldFromGlobal(c, var)
        && (reshapeReach(((IExpNode *)node)->vtype, c->cont, 0) & (ReachBorrowed | ReachVirtual)) != 0;
}

// May this place or value be a global's, or reached from one?
static int siFromGlobal(INode *e, SiCtx *c) {
    return siVisit(e, siGlobalNode, c);
}

// The local a place is of, through fields, elements and dereferences, else NULL
static VarDclNode *siPlaceLocal(INode *e) {
    for (;;) {
        switch (e->tag) {
        case CastTag:
            e = ((CastNode *)e)->exp;
            continue;
        case BorrowTag:
        case ArrayBorrowTag:
            e = ((RefNode *)e)->vtexp;
            continue;
        case DerefTag:
            e = ((StarNode *)e)->vtexp;
            continue;
        case FldAccessTag:
        case ArrIndexTag:
            e = ((FnCallNode *)e)->objfn;
            continue;
        case FnCallTag:
            if (((FnCallNode *)e)->args == NULL || ((FnCallNode *)e)->args->used == 0)
                return NULL;
            e = nodesGet(((FnCallNode *)e)->args, 0);
            continue;
        default: {
            VarDclNode *var = siNamedVar(e);
            return var && !siIsGlobalVar(var) ? var : NULL;
        }
        }
    }
}

static void siHoldFromGlobal(SiCtx *c, VarDclNode *var) {
    if (var == NULL || siIsGlobalVar(var) || siHeldFromGlobal(c, var))
        return;
    if (c->nfromglobal < SiGlobalMax)
        c->fromglobal[c->nfromglobal++] = var;
    else
        c->allfromglobal = 1;
}

// One pass over a body for the locals that may hold a global's value: one given such a
// value, one a place of which is, and one lent to be written to a call that has one
static int siGlobalLocals(INode *node, void *vc) {
    SiCtx *c = (SiCtx *)vc;
    switch (node->tag) {
    case VarDclTag: {
        VarDclNode *var = (VarDclNode *)node;
        if (var->value && siFromGlobal(var->value, c))
            siHoldFromGlobal(c, var);
        break;
    }
    case AssignTag: {
        AssignNode *asgn = (AssignNode *)node;
        if (asgn->lval->tag != VTupleTag && siFromGlobal(asgn->rval, c))
            siHoldFromGlobal(c, siPlaceLocal(asgn->lval));
        else if (asgn->lval->tag == VTupleTag && siFromGlobal(asgn->rval, c)) {
            INode **nodesp;
            uint32_t cnt;
            for (nodesFor(((TupleNode *)asgn->lval)->elems, cnt, nodesp))
                siHoldFromGlobal(c, siPlaceLocal(*nodesp));
        }
        break;
    }
    case SwapTag: {
        SwapNode *swap = (SwapNode *)node;
        if (siFromGlobal(swap->lval, c) || siFromGlobal(swap->rval, c)) {
            siHoldFromGlobal(c, siPlaceLocal(swap->lval));
            siHoldFromGlobal(c, siPlaceLocal(swap->rval));
        }
        break;
    }
    case FnCallTag: {
        FnCallNode *call = (FnCallNode *)node;
        if (call->args == NULL || !siFromGlobal(node, c))
            break;
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(call->args, cnt, nodesp)) {
            INode *at = iexpGetTypeDcl(*nodesp);
            if (at && at->tag == RefTag && (permGetFlags(((RefNode *)at)->perm) & MayWrite))
                siHoldFromGlobal(c, siPlaceLocal(*nodesp));
        }
        break;
    }
    default:
        break;
    }
    return 0;
}

// SiModeNames: a global named, or a call that brings one
static int siNamesNode(INode *node, void *vc) {
    SiCtx *c = (SiCtx *)vc;
    if (node->tag == FnCallTag) {
        if (siCallNames((FnCallNode *)node, c))
            c->hit = 1;
    }
    else {
        VarDclNode *var = siNamedVar(node);
        if (var && siIsGlobalVar(var) && siReachesCont(((IExpNode *)node)->vtype, c->cont))
            c->hit = 1;
    }
    return c->hit;
}

// ---- The type modes: a function that reshapes a value of one type --------------

// Is the place written, or some value it is inside, of the collection's type: its
// whole replaced, or a field of its header written?
static int siPlaceInCont(INode *e, INode *cont) {
    for (;;) {
        if (iexpGetTypeDcl(e) == cont)
            return 1;
        switch (e->tag) {
        case CastTag:
            if (e->flags & FlagConvert)
                return 0;
            e = ((CastNode *)e)->exp;
            continue;
        case BorrowTag:
        case ArrayBorrowTag:
            e = ((RefNode *)e)->vtexp;
            continue;
        case DerefTag:
            e = ((StarNode *)e)->vtexp;
            continue;
        case FldAccessTag:
            e = ((FnCallNode *)e)->objfn;
            continue;
        case ArrIndexTag:
            if (iexpGetTypeDcl(((FnCallNode *)e)->objfn)->tag != ArrayTag)
                return 0;
            e = ((FnCallNode *)e)->objfn;
            continue;
        default:
            return 0;
        }
    }
}

// A write at this place, in a type mode: a place of the collection's type, that is
// not a local of the function's own, and, in SiModeOut, one reached from a global.
// A '_' target writes no place (siWriteHits)
static int siTypeWriteHits(INode *lval, SiCtx *c) {
    if (assignIsAnon(lval))
        return 0;
    if (lval->tag == VTupleTag) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)lval)->elems, cnt, nodesp)) {
            if (siTypeWriteHits(*nodesp, c))
                return 1;
        }
        return 0;
    }
    if (reshapeUniqueLocalOf(lval, c->cont))
        return 0;
    // The place's value stored over: the collection or enum itself, a value holding one
    // by value, or an element that owns what a borrow may point at (reshapeStoreHits);
    // or, for a collection, one of its header fields written. An enum's common field,
    // or a field of its variant, is written within the variant: no reshape
    // Under skOwnShared a field of the container written is no reshape unless the place stored
    // over is, or holds by value, a type that changes shape or an owner, which frees what it
    // points at (the manual: writing a field or an element is free; only a reshape breaks the
    // promise)
    if (!reshapeStoreHits(lval, c->cont)
            && (reshapeIsSum(c->cont) || reshapeIsOwner(c->cont) || !siPlaceInCont(lval, c->cont)
                || (c->own && !siStoredShaping(iexpGetTypeDcl(lval), 0, 1))))
        return 0;
    return c->mode != SiModeOut || siRooted(lval, c) || siFromGlobal(lval, c);
}

// May the callee write through its parameter 'k'?
static int siParmWritable(FnDclNode *callee, uint32_t k, INode *arg) {
    INode *ptype;
    if (callee && callee->vtype && callee->vtype->tag == FnSigTag && k < ((FnSigNode *)callee->vtype)->parms->used)
        ptype = iexpGetTypeDcl(nodesGet(((FnSigNode *)callee->vtype)->parms, k));
    else
        ptype = iexpGetTypeDcl(arg);
    return ptype && ptype->tag == RefTag && (permGetFlags(((RefNode *)ptype)->perm) & MayWrite);
}

// A call: each argument that reaches the parameter's pointee as a place the
// callee may write, or as storage handed on by value, is the callee's to answer
// for. A callee the compiler cannot read is taken to write.
static int siAsk(FnDclNode *fn, uint32_t k, int mode, INode *cont);

// ---- Elements that end or leave: SiModeField's other two tests ------------------
// A method reshapes a collection when it writes a field of it, when it runs a
// finalizer of an element (the storage then holds a value that is dead, and what the
// element owned is freed: a borrow into a String element's bytes dangles), or when
// it moves an element out of the storage. Writing an element in place, and moving
// elements about within the storage (a swap, a sort), end none and move none out.
// The same two tests count in SiModeStorage, which decides what type changes shape at all
// (row 353): a type none of whose functions finalized or moved out an element was never
// marked, so no borrow into it was held to the check ('r.items.clear()' while a view
// into an element's bytes is held)
static int siElementMode(SiCtx *c) {
    return c->mode == SiModeField || c->mode == SiModeStorage;
}

// Which of the compiler's declared intrinsics (mem.finalize, mem.readRaw, ...) a
// function is, or -1; its type argument comes back too
static int siIntrinsicOf(FnDclNode *callee, INode **typearg) {
    if (callee == NULL || callee->value == NULL || callee->value->tag != IntrinsicTag)
        return -1;
    *typearg = ((IntrinsicNode *)callee->value)->typearg;
    return ((IntrinsicNode *)callee->value)->intrinsicFn;
}

static INode *siStripCasts(INode *e) {
    while (e->tag == CastTag && !(e->flags & FlagConvert))
        e = ((CastNode *)e)->exp;
    return e;
}

// 'e' is a call of mem.readRaw on storage read from the parameter's pointee, of a
// type that owns something (a plain number or struct moved out leaves nothing a
// borrow could be of: no finalizer will run for it, and its bytes stay where they are)
static FnCallNode *siReadRawCall(INode *e, SiCtx *c) {
    e = siStripCasts(e);
    if (e->tag != FnCallTag)
        return NULL;
    FnCallNode *call = (FnCallNode *)e;
    if (!isNameUseNode(call->objfn))
        return NULL;
    INode *dcl = ((NameUseNode *)call->objfn)->dclnode;
    INode *typearg = NULL;
    if (dcl == NULL || dcl->tag != FnDclTag || siIntrinsicOf((FnDclNode *)dcl, &typearg) != ReadRawIntrinsic)
        return NULL;
    if (typearg != NULL && !itypeNeedsFinal(typearg))
        return NULL;
    return call->args && call->args->used > 0 && siReadsStorage(nodesGet(call->args, 0), c) ? call : NULL;
}

// A call of mem.finalize, mem.readRaw or mem.writeRaw in SiModeField. Returns 1
// when the call is one of them (so it is judged here)
static int siElementCall(FnCallNode *call, FnDclNode *callee, SiCtx *c) {
    INode *typearg = NULL;
    int which = siIntrinsicOf(callee, &typearg);
    uint32_t nargs = call->args ? call->args->used : 0;
    if (which == FinalizeIntrinsic) {
        // Of an element: a pointer into the storage. An element type with nothing to run
        // when it dies (a number, a struct of numbers) finalizes nothing
        if (nargs > 0 && siReadsStorage(nodesGet(call->args, 0), c) && (typearg == NULL || itypeNeedsFinal(typearg)))
            c->hit = 1;
        return 1;
    }
    if (which == WriteRawIntrinsic) {
        if (nargs > 1) {
            INode *value = siStripCasts(nodesGet(call->args, 1));
            FnCallNode *read = siReadRawCall(value, c);
            VarDclNode *var = siNamedVar(value);
            if (read && c->nconsumed < SiHeldMax)
                c->consumed[c->nconsumed++] = (INode *)read;       // read and written back in one
            for (int i = 0; var && i < c->nheld; ++i) {
                if (c->held[i] == var)
                    ++c->heldwrites[i];
            }
        }
        return 1;
    }
    if (which == ReadRawIntrinsic) {
        for (int i = 0; i < c->nconsumed; ++i) {
            if (c->consumed[i] == (INode *)call)
                return 1;
        }
        // Read out of the storage and not put back: it leaves
        if (siReadRawCall((INode *)call, c))
            c->hit = 1;
        return 1;
    }
    return 0;
}

// A read-only reference (an element lent to a comparison, say): what it is handed
// to cannot free or move what it points at
static int siReadOnlyRef(INode *arg) {
    INode *t = iexpGetTypeDcl(arg);
    return t != NULL && t->tag == RefTag && !(permGetFlags(((RefNode *)t)->perm) & MayWrite);
}

// An element read into a local: it leaves unless that local is only written back
static void siHoldElement(VarDclNode *var, INode *value, SiCtx *c) {
    FnCallNode *read = siReadRawCall(value, c);
    if (read == NULL)
        return;
    if (c->nheld >= SiHeldMax || c->nconsumed >= SiHeldMax) {
        c->hit = 1;
        return;
    }
    c->held[c->nheld] = var;
    c->heldwrites[c->nheld] = 0;
    c->helduses[c->nheld++] = 0;
    c->consumed[c->nconsumed++] = (INode *)read;
}

// A held local used, or the end of the body: one used otherwise than written back left
static void siCountHeldUse(INode *node, SiCtx *c) {
    VarDclNode *var = siNamedVar(node);
    for (int i = 0; var && i < c->nheld; ++i) {
        if (c->held[i] == var)
            ++c->helduses[i];
    }
}

// Is this place a field of a value of the container's type, by value, at any depth of fields
// ('s.items', 'b.shelf.items' for a 'Shelf')?
static int siIsFieldOfCont(INode *place, INode *cont) {
    for (int guard = 0; guard < 16; ++guard) {
        INode *fo = pwReceiverFieldOwner(place, 0);
        if (fo == NULL)
            return 0;
        if (fo == cont || itypeIsSame(fo, cont))
            return 1;
        // The object the field was taken from: the next place to ask of
        INode *e = reshapeUnborrow(place);
        while (e->tag == CastTag || e->tag == BorrowTag || e->tag == ArrayBorrowTag) {
            e = e->tag == CastTag ? ((CastNode *)e)->exp : ((RefNode *)e)->vtexp;
            e = reshapeUnborrow(e);
        }
        if (e->tag != FldAccessTag)
            return 0;
        place = ((FnCallNode *)e)->objfn;
    }
    return 0;
}

// A place of the container itself lent writable to a callee ('push(&mut s.items, ..)', a method
// called on 's.items'), in a body read for what it does to a value of the container's type. The
// callee reshapes the container if it writes a field of what it is lent, whatever the argument's
// type says: the container's own storage is that collection. A place that holds no storage (a
// number field) is no reshape. Returns 1 with the hit (or the pending answer) set, as siCallType
// reads it
static int siFieldLentWritable(FnCallNode *call, FnDclNode *callee, int visible, SiCtx *c) {
    if (c->cont == NULL || c->cont->tag != StructTag || callee == NULL || callee->vtype == NULL
            || callee->vtype->tag != FnSigTag)
        return 0;
    uint32_t nargs = call->args ? call->args->used : 0;
    for (uint32_t k = 0; k < nargs; ++k) {
        INode *ba = nodesGet(call->args, k);
        while (ba->tag == CastTag && !(ba->flags & FlagConvert))
            ba = ((CastNode *)ba)->exp;
        if ((ba->tag != BorrowTag && ba->tag != ArrayBorrowTag) || !siParmWritable(callee, k, ba))
            continue;
        INode *lent = ((RefNode *)ba)->vtexp;
        INode *lt = iexpGetTypeDcl(lent);
        if (lt == NULL || !siTypeHoldsStorage(lt) || !siIsFieldOfCont(ba, c->cont)
                || reshapeUniqueLocalOf(lent, c->cont))
            continue;
        // Asked of what is reached through a global only where the place came from one
        if (c->mode == SiModeOut && !siRooted(ba, c) && !siFromGlobal(ba, c))
            continue;
        int answer = visible ? siAsk(callee, k, SiModeField, NULL) : SiYes;
        if (answer == SiYes) {
            c->hit = 1;
            return 1;
        }
        if (answer == SiPending)
            c->pending = 1;
    }
    return 0;
}

// A call, in a type mode (SiModeType, SiModeOut). Every argument that can reach
// a value of the collection's type, other than a value the function owns whole, is
// either that value lent to be written (the callee is asked about that parameter)
// or something holding it (the callee is asked about the type). With no argument
// that can, only a callee that reshapes one without any, through a global, is
// one that does. A callee the compiler cannot read is taken to reshape what its
// arguments reach.
static int siGlobalsReach(FnDclNode *fn, INode *cont, int *pending);
static void siCallType(FnCallNode *call, SiCtx *c) {
    INode *fnn = call->objfn;
    FnDclNode *callee = isNameUseNode(fnn) && ((NameUseNode *)fnn)->dclnode && ((NameUseNode *)fnn)->dclnode->tag == FnDclTag
        ? (FnDclNode *)((NameUseNode *)fnn)->dclnode : NULL;
    if (callee && ((callee->dclinfo.facts & DclIntrinsic) || (callee->value && callee->value->tag == IntrinsicTag)
            || fnDclIsInit(callee)))
        return;
    // A call through a virtual reference marked '+ ShapeKeeping' reshapes nothing
    // (checked where the value became the reference)
    if (shapeKeepingCall(call))
        return;
    uint32_t nargs = call->args ? call->args->used : 0;
    if ((call->flags & FlagLvalOp) && nargs > 0 && siTypeWriteHits(nodesGet(call->args, 0), c)) {
        c->hit = 1;
        return;
    }
    int visible = !(call->flags & FlagVDisp) && siVisible(callee);
    // A place of the container itself ('s.items', 'b.shelf.items') lent writable to a callee: the
    // callee frees or moves what the container holds, through a collection it holds that no type of
    // the argument names. The same question reshape.c asks of a callee handed a borrow of a field
    // of the container: of the callee's parameter, whether it writes a field of what it points at
    if (siFieldLentWritable(call, callee, visible, c))
        return;
    // Into a borrow of a 'var' global: a virtual call, or a call of a function value (a '&fn' held in
    // a field, a parameter, a global or a local), runs code that is not known, which may write any
    // global without being handed it; so does an 'extern' function handed anything that can reach
    // something callable (a '&fn', a virtual reference, a closure an owner holds), which C may call
    // back (a named function the compiler cannot read is otherwise asked as before: of what it is
    // handed)
    if (c->opaquecalls && ((call->flags & FlagVDisp) || callee == NULL || shapeExternHandsCallable(call, callee))) {
        c->hit = 1;
        return;
    }
    int anyreach = 0;
    for (uint32_t k = 0; k < nargs && !c->hit; ++k) {
        INode *arg = nodesGet(call->args, k);
        INode *ba = arg;
        while (ba->tag == CastTag && !(ba->flags & FlagConvert))
            ba = ((CastNode *)ba)->exp;
        INode *at = iexpGetTypeDcl(arg);
        unsigned reach = reshapeReach(at, c->cont, 1);
        // A value the function owns whole, lent or handed over, is nobody else's; but what
        // it reaches past a shared 'mut' owner it holds may be. An owner converted to the
        // borrow the callee takes ('mine.rc.clear()') is asked of the owner's own type.
        // (An owner copied out of a global is not the function's: what it points at is the
        // global's)
        if (c->mode == SiModeOut) {
            if (!siRooted(ba, c) && !siFromGlobal(ba, c))
                continue;
        }
        else if (!((reach | reshapeReach(iexpGetTypeDcl(ba), c->cont, 1)) & ReachSharedOwner)
                && ((ba->tag == BorrowTag && reshapeUniqueLocalOf(((RefNode *)ba)->vtexp, c->cont))
                    || reshapeUniqueLocalOf(ba, c->cont)))
            continue;
        if (reach == 0)
            continue;
        if (at->tag == RefTag && itypeGetTypeDcl(((RefNode *)at)->vtexp) == c->cont) {
            if (!siParmWritable(callee, k, arg))
                continue;
            if (!visible)
                c->hit = 1;
            else {
                int answer = siAsk(callee, k, SiModeField, NULL);
                if (answer == SiYes)
                    c->hit = 1;
                else if (answer == SiPending)
                    c->pending = 1;
            }
        }
        else
            anyreach = 1;
    }
    if (c->hit)
        return;
    // A function whose body an include file leaves out states what it reshapes through a global
    // (its '@reshapes' record, shapeReshapeRecord): the library's own globals, and what it runs, are
    // not visible here. Only the question p7's path asks, handed nothing that reaches the type
    // (a callee handed such an argument is taken to reshape below)
    if (callee && c->cont && shapeRecordReshapes(callee, c->cont)) {
        c->hit = 1;
        return;
    }
    if (anyreach && !visible)
        c->hit = 1;
    else if (visible && (anyreach || siGlobalsReach(callee, c->cont, &c->pending))) {
        // Handed what reaches the type: the callee through any parameter or global.
        // Handed nothing that does: only through a global, and only if some global
        // holds one
        int answer = siAsk(callee, 0, c->opaque ? (anyreach ? SiModeTypeG : SiModeOutG)
            : c->opaquecalls ? (anyreach ? SiModeTypeG : SiModeOutN)
            : anyreach ? SiModeType : SiModeOut, c->cont);
        if (answer == SiYes)
            c->hit = 1;
        else if (answer == SiPending)
            c->pending = 1;
    }
}

// ---- A write through, or a death of, a virtual reference held -----------------
// '+ ShapeKeeping' (skHeld). A body that calls a method declared to write through its 'self'
// on a virtual reference it holds, or that lets such a reference die, runs code that is not
// read: what is behind the reference, which has captured what the type does not show. Held is
// anything but a parameter the walk was not told is held (every parameter of the value's method is);
// a reference marked '+ ShapeKeeping' promises for itself. The walk goes through every function the body calls and every 'final' a death in
// it runs, whatever they are handed. A function whose body a generated include file leaves out is
// asked of its record (siHeldBodiless, shapeHeldRecord). Not asked: a call of a method declared to
// read ('self &'), and a call of a function reference

typedef struct {
    FnDclNode *fn;
    uint32_t held;          // which of its parameters are held (past 32: all)
} SiHeldFn;

typedef struct SiHeldWalk {
    SiHeldFn *fns;          // the functions to walk
    uint32_t n, cap;
    FnDclNode *fn;          // the function being walked
    uint32_t held;          // and which of its parameters are held
    int found;
    // Unseen calls count (row 1707): a read-only virtual call, a call through a function value, and a
    // named function handed on are taken to reshape what a shared owner or global reaches. Set where
    // the value reaches such a thing (skHeld), or where a record is made for an importer
    int strict;
    INode *site;            // the call or death found
    FnDclNode *sitefn;      // the function it is in
    int pending;            // a body the walk reaches is not type checked yet
    FnDclNode *imported;    // the function an include file declares without its body, whose record gave 'found'
    // Collecting (shapeReshapeRecord): the walk finds nothing, goes through every function the body
    // runs, and gathers the '@reshapes' keys of each function an include file leaves the body out of
    int collect;
    const char **keys;
    uint32_t nkeys, keycap;
    // Collecting: the walk met code it cannot read (a virtual call, a function value, a death that
    // runs what is behind a virtual reference, an extern handed a callable), which may run any
    // function, an include file's among them
    int opaque;
} SiHeldWalk;

// A function a generated include file declares without its body: 'extern', in a file carrying line
// marks. Its record (FnDclNode.heldwrites) says what the held walk found in the body the package was
// compiled with. A hand-written 'extern' has no body to read and no record, here or from source
static int siBodiless(FnDclNode *fn) {
    return fn != NULL && (fn->flags & FlagExtern) && fn->lexer != NULL && (fn->lexer->flags & LexLineMarks);
}

static int siHeldStrict;    // what the next walk's 'strict' is: set by skHeld and shapeHeldRecord
static void siHeldFound(SiHeldWalk *w, INode *site);
static void siHeldWalkWith(FnDclNode *fn, uint32_t held, SiHeldWalk *w, int collect);

// Does the include file record that this bodiless function reshapes a value of type 'cont' through
// a global ('@reshapes', shapeReshapeRecord)? The key is the type as itypeSpellCat spells it
// (unqualified), so a same-named type of another module only makes the answer yes, never no
int shapeRecordReshapes(FnDclNode *callee, INode *cont) {
    if (callee == NULL || cont == NULL || callee->nreshapekeys == 0 || !siBodiless(callee))
        return 0;
    // itypeSpellCat appends, so the buffer starts empty
    char key[256] = "";
    itypeSpellCat(key, sizeof(key), cont, 0);
    for (uint32_t i = 0; i < callee->nreshapekeys; ++i) {
        if (strcmp(callee->reshapekeys[i], key) == 0)
            return 1;
    }
    return 0;
}

// Every key an include file's '@reshapes' gave, whichever function: the importer's knowledge of
// globals it cannot see. Filled by the parser as include files are read (they are read at import,
// before any body is checked, and the answer is not memoised, so it is never stale)
static char **rkKeys = NULL;
static uint32_t rkUsed = 0;
static uint32_t rkCap = 0;

void shapeRecordKeyAdd(const char *key) {
    for (uint32_t i = 0; i < rkUsed; ++i) {
        if (strcmp(rkKeys[i], key) == 0)
            return;
    }
    if (rkUsed == rkCap) {
        char **old = rkKeys;
        rkCap = rkCap ? rkCap * 2 : 16;
        rkKeys = (char **)memAllocBlk(rkCap * sizeof(char *));
        if (old)
            memcpy(rkKeys, old, rkUsed * sizeof(char *));
    }
    size_t len = strlen(key);
    char *copy = (char *)memAllocBlk(len + 1);
    memcpy(copy, key, len + 1);
    rkKeys[rkUsed++] = copy;
}

// Is 'cont' a type some include file records a reshape of through a global? Then a global of a
// library reaches it, though no global of this compile does
int shapeRecordKeyKnown(INode *cont) {
    if (rkUsed == 0 || cont == NULL)
        return 0;
    char key[256] = "";
    itypeSpellCat(key, sizeof(key), cont, 0);
    for (uint32_t i = 0; i < rkUsed; ++i) {
        if (strcmp(rkKeys[i], key) == 0)
            return 1;
    }
    return 0;
}

// Did any include file record a reshape through a global?
static int shapeRecordKeysAny(void) {
    return rkUsed != 0;
}

// What 'fn' runs through visible bodies (row 1243): the '@reshapes' keys of every include-file
// function it runs, and whether it also runs code that is not read (SiHeldWalk.opaque). Memoised by
// function once its bodies are all read
typedef struct {
    FnDclNode *fn;
    const char **keys;
    uint32_t nkeys;
    int opaque;
} SiRunsMemo;
static SiRunsMemo *srMemo = NULL;
static uint32_t srUsed = 0, srCap = 0;

// May a callee that reshapes a value of type 'cont' only through a global do so through a library's
// global? Only if it runs, through visible bodies, an include-file function whose record holds the
// key of 'cont', or may run one (code not read). A recorded key says that some library function
// reshapes such a value through its own global: it reaches no further than the calls that run it
static SiRunsMemo *siRunsMemoOf(FnDclNode *fn) {
    SiRunsMemo *m = NULL;
    for (uint32_t i = 0; i < srUsed; ++i) {
        if (srMemo[i].fn == fn)
            m = &srMemo[i];
    }
    if (m == NULL) {
        SiHeldWalk w;
        siHeldWalkWith(fn, 0, &w, 1);
        if (w.pending) {
            // A body not read yet may run anything: not memoised, asked again later
            free((void *)w.keys);
            return NULL;
        }
        if (srUsed == srCap) {
            srCap = srCap ? srCap * 2 : 64;
            srMemo = (SiRunsMemo *)realloc(srMemo, srCap * sizeof(SiRunsMemo));
            if (srMemo == NULL)
                errorExit(ExitMem, "Error: Out of memory");
        }
        m = &srMemo[srUsed++];
        m->fn = fn;
        m->keys = w.keys;
        m->nkeys = w.nkeys;
        m->opaque = w.opaque;
    }
    return m;
}

// A body the walk reaches that is not type checked yet leaves it unsettled: *pending is set and the
// answer is no, so that no question is asked, and no answer kept, on a guess (a callee asked as
// reaching a global when it may not, answers yes by what it cannot tell, and the answer is kept)
static int siRunsRecordKey(FnDclNode *fn, INode *cont, int *pending) {
    if (fn == NULL || !siVisible(fn))
        return 1;
    char key[256] = "";
    itypeSpellCat(key, sizeof(key), cont, 0);
    SiRunsMemo *m = siRunsMemoOf(fn);
    if (m == NULL) {
        *pending = 1;
        return 0;
    }
    if (m->opaque)
        return 1;
    for (uint32_t i = 0; i < m->nkeys; ++i) {
        if (strcmp(m->keys[i], key) == 0)
            return 1;
    }
    return 0;
}

// Does 'fn', stored as one of a MemRegion's hooks, run through visible bodies an include-file
// function with a record (any key)? The record query takes a call through a hook as read (a
// region's hook is installed by user code), so a function that does is refused where it is
// installed (reshapeHookRecordCheck). A hook that runs code not read is not refused: an
// allocator ends in extern memory functions, and refusing those would refuse every region
int shapeHookRunsRecord(FnDclNode *fn) {
    if (rkUsed == 0 || fn == NULL || !siVisible(fn))
        return 0;
    SiRunsMemo *m = siRunsMemoOf(fn);
    return m != NULL && m->nkeys > 0;
}

// A function stored into one of a MemRegion's hooks ('hook' names it: allocFn, resizeFn, releaseFn,
// sizeFn): refused, at 'at', if it runs an include-file function with a record. The record query
// reads a call through a hook as running nothing recorded, which holds because of this check. A
// function named directly ('&fn') is checked; a hook value from anywhere else is not read
void shapeHookRecordCheck(INode *at, INode *val, const char *hook) {
    while (val) {
        if (val->tag == BorrowTag || val->tag == ArrayBorrowTag)
            val = ((RefNode *)val)->vtexp;
        else if (val->tag == CastTag)
            val = ((CastNode *)val)->exp;
        else
            break;
    }
    if (val == NULL || !isNameUseNode(val) || ((NameUseNode *)val)->dclnode == NULL
            || ((NameUseNode *)val)->dclnode->tag != FnDclTag)
        return;
    FnDclNode *fn = (FnDclNode *)((NameUseNode *)val)->dclnode;
    if (shapeHookRunsRecord(fn))
        errorMsgNode(at, ErrorRegionHook,
            "'%s' is stored as a region's '%s', and runs a function an include file records the reshapes of. A call through a region's hook is not read, so a hook that reshapes a collection through a library's global would reach it unseen. Move that work out of the hook.",
            &fn->namesym->namestr, hook);
}

// Does a global reach 'cont' for a question asked of 'fn': a global of this compile
// (reshapeGlobalsReach), or a library's, known only by what an include file records ('@reshapes'),
// and then only if 'fn' may run a function that records it (siRunsRecordKey). A body not checked
// yet that decides it: not settled, so no (shapeUnsettled: the walk is made again)
static int siGlobalsReach(FnDclNode *fn, INode *cont, int *pending) {
    if (reshapeGlobalsReach(cont))
        return 1;
    return shapeRecordKeyKnown(cont) && siRunsRecordKey(fn, cont, pending);
}

// Could a call of 'fn' run a function an include file records a reshape of 'cont' for (a library's
// private global, which this compile cannot see). A body not checked yet: yes, an extra walk is safe
int shapeCallRunsRecord(FnDclNode *fn, INode *cont) {
    int pending = 0;
    return shapeRecordKeyKnown(cont) && (siRunsRecordKey(fn, cont, &pending) || pending);
}

int reshapeGlobalsReachFor(FnDclNode *fn, INode *cont) {
    int pending = 0;
    int reach = siGlobalsReach(fn, cont, &pending);
    if (pending)
        ++shapeUnsettled;
    return reach;
}

// What the include file records of 'fn', a function it cuts to 'extern' (incRecordHeld): every
// type of a value a global of the compile reaches (reshapeGlobalConts) that the body, or what it
// runs, reshapes through a global when handed nothing (shapeTypeReshapes, p7's question). The keys
// are allocated here; returns how many
uint32_t shapeReshapeRecord(FnDclNode *fn, char ***keysp) {
    *keysp = NULL;
    fnSigDemand(fn);
    if (!siVisible(fn) || fn->vtype == NULL || fn->vtype->tag != FnSigTag || !siBodyReady(fn))
        return 0;
    INode **all;
    uint32_t n = reshapeGlobalConts(&all);
    // A copy: asking may note more globals, which rebuilds the list
    INode **conts = (INode **)memAllocBlk((n ? n : 1) * sizeof(INode *));
    if (n)
        memcpy(conts, all, n * sizeof(INode *));
    // What every function this one runs, an include file's among them, records: this module's own
    // globals may not reach the type that a library's global does (a library that calls another's)
    SiHeldWalk w;
    siHeldWalkWith(fn, 0, &w, 1);
    char **keys = (char **)memAllocBlk((n + w.nkeys + 1) * sizeof(char *));
    uint32_t nkeys = 0;
    for (uint32_t i = 0; i < w.nkeys; ++i) {
        keys[nkeys] = (char *)memAllocBlk(strlen(w.keys[i]) + 1);
        strcpy(keys[nkeys], w.keys[i]);
        ++nkeys;
    }
    free((void *)w.keys);
    for (uint32_t i = 0; i < n; ++i) {
        // A body that cannot be read yet counts as reshaping (SiPending), as everywhere
        if (!shapeTypeReshapes(fn, conts[i], 0))
            continue;
        char buf[256] = "";
        itypeSpellCat(buf, sizeof(buf), conts[i], 0);
        if (strchr(buf, '"') || strchr(buf, '\n') || strchr(buf, '\\'))
            continue;
        int dup = 0;
        for (uint32_t k = 0; k < nkeys; ++k) {
            if (strcmp(keys[k], buf) == 0)
                dup = 1;
        }
        if (dup)
            continue;
        keys[nkeys] = (char *)memAllocBlk(strlen(buf) + 1);
        strcpy(keys[nkeys], buf);
        ++nkeys;
    }
    *keysp = keys;
    return nkeys;
}

// What the record of a bodiless function says of a call that holds the parameters 'held' (bit k),
// which the walk would find in its body: bit 0 of the record, whatever is held, bit k+1, parameter k
static int siRecordHits(FnDclNode *callee, uint32_t held) {
    return (callee->heldwrites & 1) || ((callee->heldwrites >> 1) & held) != 0;
}

static void siHeldBodiless(FnDclNode *callee, uint32_t held, INode *at, SiHeldWalk *w) {
    if (w->collect) {
        for (uint32_t i = 0; i < callee->nreshapekeys; ++i) {
            uint32_t k = 0;
            while (k < w->nkeys && strcmp(w->keys[k], callee->reshapekeys[i]) != 0)
                ++k;
            if (k < w->nkeys)
                continue;
            if (w->nkeys == w->keycap) {
                w->keycap = w->keycap ? w->keycap * 2 : 16;
                w->keys = (const char **)realloc((void *)w->keys, w->keycap * sizeof(char *));
                if (w->keys == NULL)
                    errorExit(ExitMem, "Error: Out of memory");
            }
            w->keys[w->nkeys++] = callee->reshapekeys[i];
        }
        return;
    }
    if (siRecordHits(callee, held)) {
        if (!w->found)
            w->imported = callee;
        siHeldFound(w, at);
    }
}

static void siHeldFound(SiHeldWalk *w, INode *site) {
    if (w->found || w->collect)
        return;
    w->found = 1;
    w->site = site;
    w->sitefn = w->fn;
}

static void siHeldAdd(SiHeldWalk *w, FnDclNode *fn, uint32_t held) {
    if (!siBodyReady(fn) && !structLayoutInFlight())
        fnCallDemandCandidates((INode *)fn);
    for (uint32_t i = 0; i < w->n; ++i) {
        if (w->fns[i].fn == fn && w->fns[i].held == held)
            return;
    }
    if (w->n == w->cap) {
        w->cap = w->cap ? w->cap * 2 : 64;
        w->fns = (SiHeldFn *)realloc(w->fns, w->cap * sizeof(SiHeldFn));
        if (w->fns == NULL)
            errorExit(ExitMem, "Error: Out of memory");
    }
    w->fns[w->n].fn = fn;
    w->fns[w->n++].held = held;
}

// Is the value 'e' held: anything but a parameter the caller handed in (or a borrow or view
// of it), a function named, or a value an 'init' or a type literal builds where it is used
static int siHeldExpr(INode *e, SiHeldWalk *w) {
    for (;;) {
        switch (e->tag) {
        case CastTag:
            e = ((CastNode *)e)->exp;
            continue;
        case BorrowTag:
        case ArrayBorrowTag:
            e = ((RefNode *)e)->vtexp;
            continue;
        case DerefTag:
            e = ((StarNode *)e)->vtexp;
            continue;
        case TypeLitTag:
            return 0;
        case FnCallTag:
        {
            INode *fnn = ((FnCallNode *)e)->objfn;
            INode *dcl = isNameUseNode(fnn) ? ((NameUseNode *)fnn)->dclnode : NULL;
            return !(dcl && dcl->tag == FnDclTag && fnDclIsInit((FnDclNode *)dcl));
        }
        default:
        {
            if (!isNameUseNode(e))
                return 1;
            INode *dcl = ((NameUseNode *)e)->dclnode;
            // A function named is read where it is called, unless it is handed on: then it is a
            // function value that arrives in a parameter, which is unread (row 1707)
            if (dcl && dcl->tag == FnDclTag)
                return w->strict;
            FnSigNode *sig = (FnSigNode *)w->fn->vtype;
            for (uint32_t k = 0; k < sig->parms->used && k < 32; ++k) {
                if (nodesGet(sig->parms, k) == dcl)
                    return (w->held >> k) & 1;
            }
            return 1;
        }
        }
    }
}

// Is the method a virtual call dispatches to declared to write through its 'self': anything
// but a reference whose permission cannot write
static int siHeldWrites(FnDclNode *meth) {
    FnSigNode *sig = meth && meth->vtype && meth->vtype->tag == FnSigTag ? (FnSigNode *)meth->vtype : NULL;
    INode *self = sig && sig->parms->used > 0 ? iexpGetTypeDcl(nodesGet(sig->parms, 0)) : NULL;
    if (self == NULL || self->tag != RefTag)
        return 1;
    INode *perm = ((RefNode *)self)->perm;
    return perm != NULL && perm != unknownType && (permGetFlags(perm) & MayWrite) != 0;
}

// An enum's method called through a reference to the enum, or on a value borrowed for the
// call, is dispatched on the tag: fnCallLowerTraitMethod converts that reference to '&<' of
// the same enum and marks the call dispatched. No virtual reference is held there, and what
// runs is a variant's method. The enum of such a receiver, else NULL
static StructNode *siTagReceiver(INode *recv) {
    INode *vref = iexpGetTypeDcl(recv);
    if (vref->tag != VirtRefTag)
        return NULL;
    INode *to = itypeGetTypeDcl(((RefNode *)vref)->vtexp);
    if (to->tag != StructTag || !(to->flags & TraitType) || !(to->flags & HasTagField)
            || ((StructNode *)to)->derived == NULL)
        return NULL;
    while (recv->tag == CastTag) {
        recv = ((CastNode *)recv)->exp;
        INode *from = iexpGetTypeDcl(recv);
        if (from->tag == RefTag)
            return itypeGetTypeDcl(((RefNode *)from)->vtexp) == to ? (StructNode *)to : NULL;
    }
    return NULL;
}

// A call dispatched by tag may run the method of any variant: each is walked
static void siHeldVariants(StructNode *owner, FnDclNode *meth, uint32_t held, INode *at, SiHeldWalk *w) {
    if (owner->derived == NULL)
        return;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(owner->derived, cnt, nodesp)) {
        if ((*nodesp)->tag != StructTag)
            continue;
        StructNode *variant = (StructNode *)*nodesp;
        INode *binding = namespaceFind(&variant->namespace, meth->namesym);
        FnDclNode *own = binding ? iNsTypeFindVrefMethod(binding, meth, NULL) : NULL;
        if (own && siBodiless(own))
            siHeldBodiless(own, held, at, w);
        else if (own && siVisible(own))
            siHeldAdd(w, own, held);
        siHeldVariants(variant, meth, held, at, w);
    }
}

int shapeIsRegionHookName(const char *nm) {
    return strcmp(nm, "allocFn") == 0 || strcmp(nm, "resizeFn") == 0 || strcmp(nm, "releaseFn") == 0
        || strcmp(nm, "sizeFn") == 0;
}

// Is 'v', a call's callee, one of core's MemRegion hook fields (allocFn, resizeFn, releaseFn,
// sizeFn), or a local holding one ('let f = resizeFn; f(...)', as MemRegion's methods call them)?
// User code installs a hook, so what a hook runs is checked where it is installed
// (reshapeHookRecordCheck), and the record query takes a call through one as read
static int siRegionHookField(INode *v) {
    if (v && isNameUseNode(v) && ((NameUseNode *)v)->dclnode && ((NameUseNode *)v)->dclnode->tag == VarDclTag)
        v = ((VarDclNode *)((NameUseNode *)v)->dclnode)->value;
    if (v == NULL || v->tag != FldAccessTag)
        return 0;
    FnCallNode *fa = (FnCallNode *)v;
    if (fa->methfld == NULL || !isNameUseNode(fa->methfld) || !coreIsRegion(iexpGetDerefTypeDcl(fa->objfn)))
        return 0;
    return shapeIsRegionHookName(&((NameUseNode *)fa->methfld)->namesym->namestr);
}

static void siHeldCall(FnCallNode *call, SiHeldWalk *w) {
    INode *fnn = call->objfn;
    FnDclNode *callee = isNameUseNode(fnn) && ((NameUseNode *)fnn)->dclnode && ((NameUseNode *)fnn)->dclnode->tag == FnDclTag
        ? (FnDclNode *)((NameUseNode *)fnn)->dclnode : NULL;
    if (callee && ((callee->dclinfo.facts & DclIntrinsic) || (callee->value && callee->value->tag == IntrinsicTag)))
        return;
    if (shapeKeepingCall(call))
        return;
    uint32_t nargs = call->args ? call->args->used : 0;
    StructNode *tagged = NULL;
    if (call->flags & FlagVDisp) {
        if (nargs == 0)
            return;
        INode *recv = nodesGet(call->args, 0);
        tagged = siTagReceiver(recv);
        if (tagged == NULL) {
            w->opaque = 1;
            // A read-only method runs code not read here as well, and it may write through a shared
            // owner it holds or store into a global (row 1707): counted when the value reaches one
            if (iexpGetTypeDcl(recv)->tag == VirtRefTag && siHeldExpr(recv, w) && (w->strict || siHeldWrites(callee)))
                siHeldFound(w, (INode *)call);
            return;
        }
    }
    // A function reference is asked as before, of what it is handed, and a callee with no body here
    // and no record in its include file as well
    if (callee == NULL || (tagged == NULL && !siVisible(callee) && !siBodiless(callee))) {
        // A function value, or a function with no body here: what it runs is not read. A type named
        // as a call makes a value: it runs the 'init' its construction selects, whichever of the
        // declared ones that is, so each is read as a named call of it; a type declaring none runs
        // nothing
        INode *named = isNameUseNode(fnn) ? ((NameUseNode *)fnn)->dclnode : NULL;
        if (callee == NULL && named != NULL && isTypeNode(named)) {
            INode *owner = itypeGetTypeDcl(named);
            INode *inits = owner && owner->tag == StructTag ? iNsTypeFindFnField((INsTypeNode *)owner, initMethodName) : NULL;
            INode **candp = NULL;
            uint32_t ncand = 0;
            if (inits && inits->tag == FnDclTag) {
                candp = &inits;
                ncand = 1;
            }
            else if (inits && inits->tag == FnOverloadDclTag) {
                candp = &nodesGet(((FnOverloadDclNode *)inits)->overloads, 0);
                ncand = ((FnOverloadDclNode *)inits)->overloads->used;
            }
            else if (inits)
                w->opaque = 1;
            for (uint32_t k = 0; k < ncand; ++k) {
                FnDclNode *cand = (FnDclNode *)candp[k];
                uint32_t allheld = w->collect ? 0 : 0xFFFFFFFFu;
                if (cand->tag != FnDclTag)
                    w->opaque = 1;
                else if (siBodiless(cand))
                    siHeldBodiless(cand, allheld, (INode *)call, w);
                else if (siVisible(cand))
                    siHeldAdd(w, cand, allheld);
                else if (!(cand->flags & FlagExtern))
                    w->opaque = 1;
            }
        }
        else if (callee == NULL && w->collect && siRegionHookField(fnn)) {
            // The record query only: what a region's hook runs is checked where it is installed
        }
        else if (callee == NULL || !(callee->flags & FlagExtern)) {
            w->opaque = 1;
            // A function value, held or handed in: what it runs is not read (row 1707)
            if (callee == NULL && w->strict && siHeldExpr(fnn, w))
                siHeldFound(w, (INode *)call);
        }
        else {
            for (uint32_t k = 0; k < nargs; ++k) {
                if (shapeExternReachesCallable(iexpGetTypeDcl(nodesGet(call->args, k))))
                    w->opaque = 1;
            }
        }
        return;
    }
    uint32_t held = 0;
    for (uint32_t k = 0; k < nargs && k < 32; ++k) {
        if (siHeldExpr(nodesGet(call->args, k), w))
            held |= 1u << k;
    }
    // An 'init' is a body like another, run where a value is made: the construction's arguments
    // are the parameters after its 'self: &new', the memory to fill, which holds no value yet
    if (fnDclIsInit(callee))
        held = (held << 1) | (held & 0x80000000u);
    // Collecting, what is held does not matter: each function is walked once
    if (w->collect)
        held = 0;
    if (tagged)
        siHeldVariants(tagged, callee, held, (INode *)call, w);
    else if (siBodiless(callee))
        siHeldBodiless(callee, held, (INode *)call, w);
    else
        siHeldAdd(w, callee, held);
}

// A death in a body the walk reads: an owning virtual reference frees what is behind it, and a
// 'final' is walked, with the dying value held
static int siHeldDeath(ShapeDeath *death, SiHeldWalk *w, INode *at) {
    if (death->kind == DeathUnsettled)
        w->pending = 1;
    else if (death->kind == DeathVirtual) {
        w->opaque = 1;
        // A generator whose step is not checked yet is read later
        GenInfo *gen = death->self->tag == StructTag && yieldAny() ? yieldGenOfStruct(death->self) : NULL;
        if (gen && (gen->step == NULL || !siBodyReady(gen->step)))
            w->pending = 1;
        else
            siHeldFound(w, at);
    }
    else if (death->kind == DeathFinal && siBodiless(death->final))
        siHeldBodiless(death->final, 1, at, w);
    else if (death->kind == DeathFinal && siVisible(death->final))
        siHeldAdd(w, death->final, 1);
    return w->found;
}

static void siDeathNode(INode *node, SiCtx *c);
static int siDeathAsk(ShapeDeath *death, void *vc);

static int siHeldNode(INode *node, void *vc) {
    SiCtx *c = (SiCtx *)vc;
    if (node->tag == FnCallTag)
        siHeldCall((FnCallNode *)node, c->heldwalk);
    c->hitnode = node;
    siDeathNode(node, c);
    return c->heldwalk->found;
}

// Walk 'fn', with the parameters 'held' taken as held, and everything it runs. 'w' says what was
// found; the caller frees nothing
static void siHeldWalkWith(FnDclNode *fn, uint32_t held, SiHeldWalk *w, int collect) {
    memset(w, 0, sizeof(*w));
    w->collect = collect;
    w->strict = siHeldStrict;
    siHeldAdd(w, fn, held);
    for (uint32_t i = 0; i < w->n && !w->found; ++i) {
        FnDclNode *f = w->fns[i].fn;
        fnBodyDemandReach(f);
        if (!siBodyReady(f)) {
            w->pending = 1;
            continue;
        }
        w->fn = f;
        w->held = w->fns[i].held;
        SiCtx ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.mode = SiModeHeld;
        ctx.releasesknown = f->releasesknown;
        ctx.heldwalk = w;
        siVisit(f->value, siHeldNode, &ctx);
        // A held parameter taken by value dies here, but for 'self', whose death is asked of
        // the value itself (skDeath)
        FnSigNode *sig = (FnSigNode *)f->vtype;
        for (uint32_t k = 0; k < sig->parms->used && k < 32 && !w->found; ++k) {
            VarDclNode *parm = (VarDclNode *)nodesGet(sig->parms, k);
            if (((w->held >> k) & 1) && parm->namesym != selfName
                    && (!ctx.releasesknown || (parm->flowlend & VarLendReleased))) {
                ctx.hitnode = (INode *)parm;
                shapeEachDeath(parm->vtype, siDeathAsk, &ctx);
            }
        }
    }
    free(w->fns);
    w->fns = NULL;
}

static void siHeldWalk(FnDclNode *fn, uint32_t held, SiHeldWalk *w) {
    siHeldWalkWith(fn, held, w, 0);
}

// ---- A death in a body read in a type mode ------------------------------------

static void siDeathAnswer(int answer, SiCtx *c) {
    if (answer == SiYes)
        c->hit = 1;
    else if (answer == SiPending)
        c->pending = 1;
}

// Each piece of code a death runs is asked as a written call of it is (siCallType),
// with the dying value as what it is handed
static int siDeathAsk(ShapeDeath *death, void *vc) {
    SiCtx *c = (SiCtx *)vc;
    FnDclNode *fn = death->final;
    if (c->mode == SiModeHeld)
        return siHeldDeath(death, c->heldwalk, c->hitnode);
    // An arena's death before the types it may hold are all known: asked again later
    if (death->kind == DeathUnsettled) {
        c->pending = 1;
        return 0;
    }
    if (!c->opaque) {
        // SiModeOut counts what is handed only where it came from a global
        int handed = c->mode == SiModeType || c->deathrooted;
        // A generator's frame is walked as the locals it holds
        if (death->kind == DeathFrame)
            return 0;
        if (death->kind == DeathVirtual) {
            if (handed && reshapeReach(death->self, c->cont, 1))
                c->hit = 1;
        }
        // A value that dies is the function's own as a local lent whole is (siCallType):
        // what it reaches counts only past a shared 'mut' owner or a writable borrow
        else if (handed && (reshapeReach(death->self, c->cont, 1) & ReachSharedOwner)) {
            if (!siVisible(fn))
                c->hit = 1;
            else
                siDeathAnswer(siAsk(fn, 0, SiModeType, c->cont), c);
        }
        else if (siVisible(fn) && siGlobalsReach(fn, c->cont, &c->pending))
            siDeathAnswer(siAsk(fn, 0, SiModeOut, c->cont), c);
        return c->hit;
    }
    // Code the type does not show is code that could be anything
    if (death->kind != DeathFinal) {
        c->hit = 1;
        return 1;
    }
    if (fn->flags & FlagExtern) {
        if (shapeExternReachesCallable(death->self))
            c->hit = 1;
        return c->hit;
    }
    if (!siVisible(fn)) {
        c->hit = 1;
        return 1;
    }
    int anyreach = reshapeDeathReaches(death->self, c->cont, NULL, 0);
    if (anyreach || siGlobalsReach(fn, c->cont, &c->pending))
        siDeathAnswer(siAsk(fn, 0, anyreach ? SiModeTypeG : SiModeOutG, c->cont), c);
    return c->hit;
}

// A value of 'type' dies in a body read in a type mode. 'from' (SiModeOut): it may
// have come from a global
static void siDeath(INode *type, int from, SiCtx *c) {
    if (c->hit)
        return;
    c->deathrooted = from;
    shapeEachDeath(type, siDeathAsk, c);
}

// May what is in the place or value 'e' have come from a global?
static int siDeathFrom(INode *e, SiCtx *c) {
    return c->mode == SiModeOut && !c->opaque && e && (siRooted(e, c) || siFromGlobal(e, c));
}

static void siHook(INode *reftype, int copy, SiCtx *c) {
    if (c->opaque && !c->hit)
        shapeEachHook(reftype, copy, siDeathAsk, c);
}

// What a store releases: the value it stores over, or, a '_' target, the value it takes
static void siStoreDeath(INode *lval, SiCtx *c) {
    if (lval->tag == VTupleTag) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)lval)->elems, cnt, nodesp))
            siStoreDeath(*nodesp, c);
        return;
    }
    int anon = assignIsAnon(lval);
    if (!anon && ((isNameUseNode(lval) && isExpNode(lval)) || lval->tag == DerefTag)
            && (lval->flags & FlagFirstAssign))
        return;
    siDeath(((IExpNode *)lval)->vtype, !anon && siDeathFrom(lval, c), c);
}

// A local's or by-value parameter's value dies with its scope, unless every exit hands it
// on (flow lists no release of it); a match's binding names storage that is not its own
static void siVarDeath(VarDclNode *var, SiCtx *c) {
    if (c->releasesknown && !(var->flowlend & VarLendReleased))
        return;
    if (var->scope > 0 && !(var->flags & FlagStatic) && !flowMatchBound((INode *)var))
        siDeath(var->vtype, c->mode == SiModeOut && !c->opaque && siHeldFromGlobal(c, var), c);
}

// The fields a destructure does not take die with the statement
static void siDestructDeath(DestructNode *node, SiCtx *c) {
    INode *objtype = iexpGetTypeDcl(node->exp);
    uint32_t total = objtype->tag == TTupleTag ? ((TupleNode *)objtype)->elems->used
        : objtype->tag == StructTag ? ((StructNode *)objtype)->fields.used : 0;
    for (uint32_t at = 0; at < total; ++at) {
        int taken = 0;
        for (uint32_t i = 0; i < node->names->used; ++i)
            taken |= node->index[i] == at;
        if (!taken)
            siDeath(objtype->tag == TTupleTag ? nodesGet(((TupleNode *)objtype)->elems, at)
                : ((FieldDclNode *)nodelistGet(&((StructNode *)objtype)->fields, at))->vtype,
                siDeathFrom(node->exp, c), c);
    }
}

// A node of a body, in a type mode: what it releases
static void siDeathNode(INode *node, SiCtx *c) {
    switch (node->tag) {
    case AssignTag:
        // ':=' releases nothing: the old value is the assignment's value
        if (((AssignNode *)node)->assignType != LeftAssign)
            siStoreDeath(((AssignNode *)node)->lval, c);
        return;
    case VarDclTag:
        siVarDeath((VarDclNode *)node, c);
        return;
    case TempTag:
        if (!((TempNode *)node)->kept)
            siDeath(((TempNode *)node)->vtype, siDeathFrom(((TempNode *)node)->exp, c), c);
        return;
    case DestructTag:
        siDestructDeath((DestructNode *)node, c);
        return;
    case AllocateTag:
        siHook(((IExpNode *)node)->vtype, 0, c);
        return;
    case RefCountTag:
        siHook(((IExpNode *)((RefCountNode *)node)->exp)->vtype, 1, c);
        return;
    // 'mem.finalize', as a collection's own 'final' and its 'clear' run over its elements
    case FnCallTag:
    {
        INode *objfn = ((FnCallNode *)node)->objfn;
        INode *typearg = NULL;
        INode *dcl = isNameUseNode(objfn) ? ((NameUseNode *)objfn)->dclnode : NULL;
        if (dcl && dcl->tag == FnDclTag && siIntrinsicOf((FnDclNode *)dcl, &typearg) == FinalizeIntrinsic) {
            Nodes *args = ((FnCallNode *)node)->args;
            siDeath(typearg, args && args->used > 0 && siDeathFrom(nodesGet(args, 0), c), c);
        }
        return;
    }
    default:
        return;
    }
}

static void siCall(FnCallNode *call, SiCtx *c) {
    if (c->mode >= SiModeType) {
        siCallType(call, c);
        return;
    }
    INode *fnn = call->objfn;
    FnDclNode *callee = isNameUseNode(fnn) && ((NameUseNode *)fnn)->dclnode && ((NameUseNode *)fnn)->dclnode->tag == FnDclTag
        ? (FnDclNode *)((NameUseNode *)fnn)->dclnode : NULL;
    uint32_t nargs = call->args ? call->args->used : 0;
    if ((call->flags & FlagLvalOp) && nargs > 0 && siWriteHits(nodesGet(call->args, 0), c)) {
        c->hit = 1;
        return;
    }
    if (siElementMode(c) && siElementCall(call, callee, c) && c->hit)
        return;
    int intrinsic = callee && ((callee->dclinfo.facts & DclIntrinsic) || (callee->value && callee->value->tag == IntrinsicTag));
    int visible = !(call->flags & FlagVDisp) && siVisible(callee);
    for (uint32_t k = 0; k < nargs && !c->hit; ++k) {
        INode *arg = nodesGet(call->args, k);
        int rooted = siRooted(arg, c);
        int by = 0;     // the callee is asked about its parameter k
        if (rooted && c->isref && siParmWritable(callee, k, arg)) {
            // A place of the pointee lent to be written
            if (intrinsic) {
                INode *at = iexpGetTypeDcl(arg);
                if (at->tag == RefTag && (c->mode == SiModeField || siTypeHoldsStorage(((RefNode *)at)->vtexp)))
                    c->hit = 1;
                continue;
            }
            by = 1;
        }
        else if (!intrinsic && siReadsStorage(arg, c)
                && !(c->mode == SiModeField && siReadOnlyRef(arg)))
            by = 1;     // storage handed on by value: a free or a realloc, in a callee
        if (!by)
            continue;
        if (!visible)
            c->hit = 1;
        else {
            int answer = siAsk(callee, k, c->mode, NULL);
            if (answer == SiYes)
                c->hit = 1;
            else if (answer == SiPending)
                c->pending = 1;
        }
    }
}

// A local is given a value: a reference to a place of the parameter's pointee
// makes it another name for that place, and a copy of storage read from it makes
// it hold that storage. What is then done through it is done to the parameter's
static void siNote(VarDclNode *var, INode *value, SiCtx *c) {
    if (var == NULL || value == NULL || siIsRoot(c, var) || siTainted(c, var))
        return;
    INode *vt = iexpGetTypeDcl((INode *)var);
    if (vt != NULL && vt->tag == RefTag) {
        if (c->nalias < SiAliasMax && siRooted(value, c))
            c->alias[c->nalias++] = var;
    }
    else if (c->ntaint < SiTaintMax && siReadsStorage(value, c))
        c->taint[c->ntaint++] = var;
}

static int siWalkNode(INode *node, void *vc) {
    SiCtx *c = (SiCtx *)vc;
    int types = c->mode >= SiModeType;
    // What a local holds a reference to is followed to a parameter's pointee, and to a global
    int notes = !types || c->mode == SiModeOut;
    if (c->nheld > 0 && isNameUseNode(node) && isExpNode(node))
        siCountHeldUse(node, c);
    switch (node->tag) {
    case AssignTag:
        if (types ? siTypeWriteHits(((AssignNode *)node)->lval, c) : siWriteHits(((AssignNode *)node)->lval, c))
            c->hit = 1;
        else if (notes)
            siNote(siNamedVar(((AssignNode *)node)->lval), ((AssignNode *)node)->rval, c);
        break;
    case SwapTag:
        if (types ? siTypeWriteHits(((SwapNode *)node)->lval, c) || siTypeWriteHits(((SwapNode *)node)->rval, c)
                : siWriteHits(((SwapNode *)node)->lval, c) || siWriteHits(((SwapNode *)node)->rval, c))
            c->hit = 1;
        break;
    case VarDclTag:
        if (siElementMode(c) && ((VarDclNode *)node)->value)
            siHoldElement((VarDclNode *)node, ((VarDclNode *)node)->value, c);
        if (notes)
            siNote((VarDclNode *)node, ((VarDclNode *)node)->value, c);
        break;
    case FnCallTag:
        siCall((FnCallNode *)node, c);
        break;
    default:
        break;
    }
    if (types)
        siDeathNode(node, c);
    if (c->hit && c->hitnode == NULL)
        c->hitnode = node;
    return c->hit;
}

typedef struct {
    FnDclNode *fn;
    uint32_t k;
    INode *cont;        // a type mode: the collection's type
    uint8_t mode;       // SiMode
    uint8_t state;      // SiMemoBusy or SiMemoDone, else a key held for another try
    uint8_t answer;
    uint32_t depth;
} SiMemo;

enum { SiMemoFree, SiMemoBusy, SiMemoDone };

static SiMemo *siMemo = NULL;
static uint32_t siMemoCap = 0;
static uint32_t siMemoUsed = 0;
// Set while a walk that waited is made, under the limit of globals it had then: what is
// worked out of a function is kept for every asker, so it is worked out of all of them
static int siWalkLimited = 0;
static uint32_t siDepth = 0;        // how many functions are being asked about
static uint32_t siGuess = UINT32_MAX;   // the shallowest function a guess of 'no' was made for
static INode *siHitNode = NULL;     // the node of the outermost function asked that made the answer yes, when it was worked out

static uint32_t siMemoHash(FnDclNode *fn, uint32_t k, int mode, INode *cont) {
    uint64_t h = ((uint64_t)(uintptr_t)fn * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)k * 0xC2B2AE3D27D4EB4Full)
        ^ ((uint64_t)(uintptr_t)cont * 0xD6E8FEB86659FD93ull) ^ ((uint64_t)mode << 20);
    return (uint32_t)(h >> 32);
}

static SiMemo *siMemoFind(FnDclNode *fn, uint32_t k, int mode, INode *cont) {
    if ((siMemoUsed + 1) * 2 > siMemoCap) {
        SiMemo *old = siMemo;
        uint32_t oldcap = siMemoCap;
        siMemoCap = oldcap ? oldcap * 2 : 1024;
        siMemo = (SiMemo *)memAllocBlk(siMemoCap * sizeof(SiMemo));
        memset(siMemo, 0, siMemoCap * sizeof(SiMemo));
        for (uint32_t i = 0; i < oldcap; ++i) {
            if (old[i].fn == NULL)
                continue;
            uint32_t at = siMemoHash(old[i].fn, old[i].k, old[i].mode, old[i].cont) & (siMemoCap - 1);
            while (siMemo[at].fn != NULL)
                at = (at + 1) & (siMemoCap - 1);
            siMemo[at] = old[i];
        }
    }
    uint32_t at = siMemoHash(fn, k, mode, cont) & (siMemoCap - 1);
    while (siMemo[at].fn != NULL) {
        if (siMemo[at].fn == fn && siMemo[at].k == k && siMemo[at].mode == mode && siMemo[at].cont == cont)
            return &siMemo[at];
        at = (at + 1) & (siMemoCap - 1);
    }
    siMemo[at].fn = fn;
    siMemo[at].k = k;
    siMemo[at].mode = (uint8_t)mode;
    siMemo[at].cont = cont;
    siMemo[at].state = SiMemoFree;
    ++siMemoUsed;
    return &siMemo[at];
}

// Does the body of 'fn' do what 'mode' asks, directly or through what it calls?
// The parameter modes: write storage (or, SiModeField, any field) through its
// parameter 'k' (what it points at, when it is a reference), or hand storage read
// from it to code that may free it. The type modes: reshape a value of the type
// 'cont' that is not its own local.
static int siAsk(FnDclNode *fn, uint32_t k, int mode, INode *cont) {
    fnSigDemand(fn);
    if (!siVisible(fn))
        return SiYes;
    if (!siBodyReady(fn))
        return SiPending;
    FnSigNode *sig = (FnSigNode *)fn->vtype;
    int base = mode == SiModeTypeG ? SiModeType : (mode == SiModeOutG || mode == SiModeOutN) ? SiModeOut : mode;
    int ofparm = base < SiModeType;
    // Asked under skOwnShared: its own answers, kept apart (a bit of the memo's mode)
    int own = skOwnShared && !ofparm;
    mode |= own ? SiOwnKey : 0;
    if (ofparm && k >= sig->parms->used)
        return SiYes;
    if (!ofparm)
        k = 0;
    SiMemo *m = siMemoFind(fn, k, mode, cont);
    if (m->state == SiMemoDone)
        return m->answer;
    if (m->state == SiMemoBusy) {
        // A recursion: no write found on the way round, which holds only if
        // nothing else in the cycle writes either
        if (m->depth < siGuess)
            siGuess = m->depth;
        return SiNo;
    }
    uint32_t depth = ++siDepth;
    m->state = SiMemoBusy;
    m->depth = depth;
    uint32_t savedGuess = siGuess;
    siGuess = UINT32_MAX;

    // The answer is kept, so it is of every global, whoever asks first
    uint32_t svglobals = siWalkLimited ? reshapeGlobalLimit(UINT32_MAX) : 0;
    SiCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.mode = base;
    ctx.own = own;
    ctx.opaque = (mode & ~SiOwnKey) >= SiModeTypeG && (mode & ~SiOwnKey) != SiModeOutN;
    ctx.opaquecalls = ctx.opaque || (mode & ~SiOwnKey) == SiModeOutN;
    ctx.cont = cont;
    ctx.releasesknown = fn->releasesknown;
    if (ofparm) {
        ctx.parm = (VarDclNode *)nodesGet(sig->parms, k);
        INode *ptype = iexpGetTypeDcl((INode *)ctx.parm);
        ctx.isref = ptype != NULL && ptype->tag == RefTag;
        ctx.pointee = ctx.isref ? itypeGetTypeDcl(((RefNode *)ptype)->vtexp) : NULL;
    }
    // Which locals hold what a global gave, worked out before the walk that asks: a loop
    // may store through one before the line that gives it the value
    if (base == SiModeOut) {
        int held;
        do {
            held = ctx.nfromglobal + ctx.allfromglobal;
            siVisit(fn->value, siGlobalLocals, &ctx);
        } while (ctx.nfromglobal + ctx.allfromglobal > held);
    }
    siVisit(fn->value, base == SiModeNames ? siNamesNode : siWalkNode, &ctx);
    // A parameter taken by value dies here
    if (base == SiModeType || base == SiModeOut) {
        for (uint32_t i = 0; i < sig->parms->used; ++i) {
            VarDclNode *parm = (VarDclNode *)nodesGet(sig->parms, i);
            if (!ctx.releasesknown || (parm->flowlend & VarLendReleased))
                siDeath(parm->vtype, 0, &ctx);
        }
    }
    // An element read into a local that is used otherwise than written back left
    for (int i = 0; i < ctx.nheld && !ctx.hit; ++i) {
        if (ctx.helduses[i] != ctx.heldwrites[i])
            ctx.hit = 1;
    }
    int answer = ctx.hit ? SiYes : ctx.pending ? SiPending : SiNo;
    if (siWalkLimited)
        reshapeGlobalLimit(svglobals);

    --siDepth;
    // The outermost question keeps what it found, for a message
    if (siDepth == 0)
        siHitNode = ctx.hit ? ctx.hitnode : NULL;
    m = siMemoFind(fn, k, mode, cont);      // the table may have grown
    if (answer == SiNo && siGuess < depth) {
        // It leaned on a guess about a function still being asked about: asked again
        m->state = SiMemoFree;
        siGuess = siGuess < savedGuess ? siGuess : savedGuess;
    }
    else {
        if (answer == SiPending)
            m->state = SiMemoFree;
        else {
            m->state = SiMemoDone;
            m->answer = (uint8_t)answer;
        }
        siGuess = savedGuess;
    }
    return answer;
}

static int siParamWrites(FnDclNode *fn, uint32_t k) {
    return siAsk(fn, k, SiModeStorage, NULL);
}

// The two questions a call's check asks (reshape.h). An answer not settled yet is
// taken as yes
uint32_t shapeUnsettled = 0;

int shapeParamReshapes(FnDclNode *fn, uint32_t k) {
    int answer = siAsk(fn, k, SiModeField, NULL);
    if (answer == SiPending)
        ++shapeUnsettled;
    return answer != SiNo;
}

int shapeTypeReshapes(FnDclNode *fn, INode *cont, int viaParams) {
    int answer = siAsk(fn, 0, viaParams ? SiModeType : SiModeOut, cont);
    if (answer == SiPending)
        ++shapeUnsettled;
    return answer != SiNo;
}

// Can a value of this type reach anything callable: a '&fn' (a reference to a function), a virtual
// reference ('&<Trait', '&<fn', '&<mut ...'), or a closure or trait object an owner holds ('Uni[fn]',
// 'Rc[Trait]')? By containment, a field, an element, or through a pointer or a reference: the same
// idea as reshapeReach, with code to call as the thing wanted. A type graph too large to follow is
// taken as reaching one. Only a positive answer is kept, for a struct, for a negative one found
// beneath a struct still being walked is not settled
#define SiFnSeenCap 512
static INode *siFnSeen[SiFnSeenCap];
static int siFnSeenN;
static INode **siFnYes = NULL;
static uint32_t siFnYesCap = 0;
static uint32_t siFnYesUsed = 0;

static int siFnYesHas(INode *st) {
    if (siFnYesCap == 0)
        return 0;
    uint32_t at = (uint32_t)(((uintptr_t)st >> 4) * 2654435761u) & (siFnYesCap - 1);
    while (siFnYes[at]) {
        if (siFnYes[at] == st)
            return 1;
        at = (at + 1) & (siFnYesCap - 1);
    }
    return 0;
}

static void siFnYesPut(INode *st) {
    if ((siFnYesUsed + 1) * 2 > siFnYesCap) {
        INode **old = siFnYes;
        uint32_t oldcap = siFnYesCap;
        siFnYesCap = oldcap ? oldcap * 2 : 256;
        siFnYes = (INode **)memAllocBlk(siFnYesCap * sizeof(INode *));
        memset(siFnYes, 0, siFnYesCap * sizeof(INode *));
        siFnYesUsed = 0;
        for (uint32_t i = 0; i < oldcap; ++i) {
            if (old[i])
                siFnYesPut(old[i]);
        }
    }
    uint32_t at = (uint32_t)(((uintptr_t)st >> 4) * 2654435761u) & (siFnYesCap - 1);
    while (siFnYes[at])
        at = (at + 1) & (siFnYesCap - 1);
    siFnYes[at] = st;
    ++siFnYesUsed;
}

static int siReachesFnRef(INode *type);

int shapeExternReachesCallable(INode *type) {
    siFnSeenN = 0;
    return siReachesFnRef(type);
}

static int siReachesFnRef(INode *type) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? siReachesFnRef(itypeGetTypeDcl(type)) : 0;
    case AliasDclTag:
        return siReachesFnRef(((AliasDclNode *)type)->target);
    case FnSigTag:
    case VirtRefTag:
        return 1;
    case RefTag:
    case ArrayRefTag:
        return siReachesFnRef(((RefNode *)type)->vtexp);
    case PtrTag:
        return siReachesFnRef(((StarNode *)type)->vtexp);
    case ArrayTag:
        return siReachesFnRef(arrayElemType(type));
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (siReachesFnRef(*nodesp))
                return 1;
        }
        return 0;
    }
    case StructTag:
    {
        if (siFnYesHas(type))
            return 1;
        for (int i = 0; i < siFnSeenN; ++i) {
            if (siFnSeen[i] == type)
                return 0;
        }
        if (siFnSeenN >= SiFnSeenCap)
            return 1;
        siFnSeen[siFnSeenN++] = type;
        INode **nodesp;
        uint32_t cnt;
        int found = 0;
        for (nodelistFor(&((StructNode *)type)->fields, cnt, nodesp)) {
            if (siReachesFnRef(((IExpNode *)*nodesp)->vtype)) {
                found = 1;
                break;
            }
        }
        if (!found && ((StructNode *)type)->derived) {
            for (nodesFor(((StructNode *)type)->derived, cnt, nodesp)) {
                if (siReachesFnRef(*nodesp)) {
                    found = 1;
                    break;
                }
            }
        }
        if (found)
            siFnYesPut(type);
        return found;
    }
    default:
        return 0;
    }
}

// Is this an 'extern' function handed anything that can reach something callable (a callback C can
// call back into Cone with, directly or held in a struct it is handed a pointer to)?
int shapeExternHandsCallable(FnCallNode *call, FnDclNode *callee) {
    if (callee == NULL || !(callee->flags & FlagExtern) || call->args == NULL)
        return 0;
    for (uint32_t k = 0; k < call->args->used; ++k) {
        siFnSeenN = 0;
        if (siReachesFnRef(iexpGetTypeDcl(nodesGet(call->args, k))))
            return 1;
    }
    return 0;
}

// The same, asked of a call made while a borrow into a 'var' global is held (reshape.h,
// 'globalview'): only through a global, with a call into unknown code (a virtual call, a function
// value) taken to write any
int shapeTypeWritesGlobal(FnDclNode *fn, INode *cont) {
    int answer = siAsk(fn, 0, SiModeOutG, cont);
    if (answer == SiPending)
        ++shapeUnsettled;
    return answer != SiNo;
}

// The same, asked only of what the callee's own body cannot have checked: a global it writes by
// name, or through code it cannot see (a virtual call, a function value, an extern handed a
// callable). A store through its own parameter, or the death of what that held, is not counted
int shapeTypeWritesGlobalByName(FnDclNode *fn, INode *cont) {
    int answer = siAsk(fn, 0, SiModeOutN, cont);
    if (answer == SiPending)
        ++shapeUnsettled;
    return answer != SiNo;
}

// ---- Deaths -------------------------------------------------------------------

#define SiDeathSeenCap 128
typedef struct {
    ShapeDeathFn fn;
    void *ctx;
    void (*visit)(INode *st, void *ctx);    // each struct as it is first walked (shapeEachReached)
    INode *seen[SiDeathSeenCap];    // structs walked: each is asked of once
    int n;
} SiDeathWalk;

static int siDeathWalkType(SiDeathWalk *w, INode *type);

static int siDeathRun(SiDeathWalk *w, INode *final, INode *self, int kind) {
    if (kind == DeathFinal && (final == NULL || final->tag != FnDclTag))
        return 0;
    ShapeDeath death = { kind == DeathFinal ? (FnDclNode *)final : NULL, self, (uint8_t)kind };
    return w->fn(&death, w->ctx);
}

static int siDeathLocal(INode *node, void *vc) {
    return node->tag == VarDclTag && siDeathWalkType((SiDeathWalk *)vc, ((VarDclNode *)node)->vtype);
}

// ---- The types an arena finalizes ---------------------------------------------
// An arena runs the 'final' of every value it holds (the 'alloc[T]' that made it linked
// 'typeRecord[T]().finalize'), and the walk of its death sees no 'T': it is a by-value
// parameter of a method of a 'NoLoanMut' struct. So each one is recorded, program-wide, as
// the method's signature is checked, and an arena's death walks them all: it over-approximates
// (an arena that never held a 'T' is asked of it), which can only refuse more.
static INode **siArenaTypes = NULL;
static uint32_t siArenaUsed = 0;
static uint32_t siArenaCap = 0;
static int siArenaClosed = 0;
int shapeArenaLate = 0;     // types recorded after the close (debug count)

// Record one type, once: where an arena's methods are checked (shapeArenaNote), and where an
// importer reads a type its package's include file marks as one the package allocates into an
// arena (shapeArenaImport)
static void siArenaAdd(INode *t) {
    uint32_t k = 0;
    while (k < siArenaUsed && siArenaTypes[k] != t)
        ++k;
    if (k < siArenaUsed)
        return;
    if (siArenaUsed == siArenaCap) {
        INode **old = siArenaTypes;
        siArenaCap = siArenaCap ? siArenaCap * 2 : 64;
        siArenaTypes = (INode **)memAllocBlk(siArenaCap * sizeof(INode *));
        if (old)
            memcpy(siArenaTypes, old, siArenaUsed * sizeof(INode *));
    }
    siArenaTypes[siArenaUsed++] = t;
    if (siArenaClosed)
        ++shapeArenaLate;
}

void shapeArenaImport(INode *type) {
    siArenaAdd(type);
}

uint32_t shapeArenaCount(void) {
    return siArenaUsed;
}

INode *shapeArenaAt(uint32_t i) {
    return siArenaTypes[i];
}

void shapeArenaNote(FnDclNode *fn) {
    if (!(fn->flags & FlagMethFld) || fn->vtype == NULL || fn->vtype->tag != FnSigTag)
        return;
    FnSigNode *sig = (FnSigNode *)fn->vtype;
    if (sig->parms == NULL || sig->parms->used < 2)
        return;
    INode *self = ((IExpNode *)nodesGet(sig->parms, 0))->vtype;
    self = self ? itypeGetTypeDcl(self) : NULL;
    if (self == NULL || self->tag != RefTag)
        return;
    INode *st = ((RefNode *)self)->vtexp ? itypeGetTypeDcl(((RefNode *)self)->vtexp) : NULL;
    if (st == NULL || st->tag != StructTag || ((StructNode *)st)->lends != LendsNoLoanMut)
        return;
    for (uint32_t i = 1; i < sig->parms->used; ++i) {
        INode *t = ((IExpNode *)nodesGet(sig->parms, i))->vtype;
        t = t ? itypeGetTypeDcl(t) : NULL;
        if (t == NULL || t == unknownType)
            continue;
        siArenaAdd(t);
    }
}

void shapeArenaClose(void) {
    siArenaClosed = 1;
}

static int siDeathStruct(SiDeathWalk *w, StructNode *st) {
    for (int i = 0; i < w->n; ++i) {
        if (w->seen[i] == (INode *)st)
            return 0;
    }
    // Too many to follow: taken as code the type does not show
    if (w->n == SiDeathSeenCap)
        return siDeathRun(w, NULL, (INode *)st, DeathVirtual);
    w->seen[w->n++] = (INode *)st;
    if (w->visit)
        w->visit((INode *)st, w->ctx);
    INode **nodesp;
    uint32_t cnt;
    // An enum dies as whichever of its variants the value is, each holding its own 'final's
    if (st->derived) {
        for (nodesFor(st->derived, cnt, nodesp)) {
            if (siDeathWalkType(w, *nodesp))
                return 1;
        }
        return 0;
    }
    // An open trait is held by no value
    if (st->flags & TraitType)
        return 0;
    if (siDeathRun(w, namespaceFind(&st->namespace, finalName), (INode *)st, DeathFinal))
        return 1;
    for (nodelistFor(&st->nodelist, cnt, nodesp)) {
        if ((*nodesp)->tag == FnDclTag && ((FnDclNode *)*nodesp)->namesym == enumFinalName
                && siDeathRun(w, *nodesp, (INode *)st, DeathFinal))
            return 1;
    }
    // The fields that finalize first, then the owning references (genlStructDrop)
    for (int owners = 0; owners <= 1; ++owners) {
        for (nodelistFor(&st->fields, cnt, nodesp)) {
            INode *fldtype = ((IExpNode *)*nodesp)->vtype;
            if (fldtype != NULL && fldtype != unknownType)
                fldtype = itypeGetTypeDcl(fldtype);
            int isowner = fldtype != NULL && fldtype != unknownType
                && (fldtype->tag == RefTag || fldtype->tag == VirtRefTag) && regionIsOwning(((RefNode *)fldtype)->region);
            if (isowner == owners && siDeathWalkType(w, fldtype))
                return 1;
        }
    }
    // An arena finalizes what it holds, which no field shows: each type recorded
    if (st->lends == LendsNoLoanMut) {
        if (!siArenaClosed)
            return siDeathRun(w, NULL, (INode *)st, DeathUnsettled);
        for (uint32_t i = 0; i < siArenaUsed; ++i) {
            if (siDeathWalkType(w, siArenaTypes[i]))
                return 1;
        }
    }
    // A generator left at a seam finalizes what its frame holds: the locals of its body
    GenInfo *gen = yieldAny() ? yieldGenOfStruct((INode *)st) : NULL;
    if (gen) {
        if (siDeathRun(w, NULL, (INode *)st, DeathFrame))
            return 1;
        if (gen->step == NULL || !siBodyReady(gen->step))
            return siDeathRun(w, NULL, (INode *)st, DeathVirtual);
        return siVisit(gen->step->value, siDeathLocal, w);
    }
    return 0;
}

static int siDeathWalkType(SiDeathWalk *w, INode *type) {
    if (type == NULL || type == unknownType)
        return 0;
    type = itypeGetTypeDcl(type);
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        // A lock's guard gives its lock back as it goes, whatever owns what it guards
        if (ref->perm && ref->perm != unknownType && permHeldKind(ref->perm)) {
            PermNode *held = (PermNode *)itypeGetTypeDcl(ref->perm);
            Name *name = held->held == LockHeldMut ? releaseMutMethodName : releaseReadMethodName;
            if (siDeathRun(w, iNsTypeFindFnField((INsTypeNode *)held->lock, name), (INode *)held->lock, DeathFinal))
                return 1;
        }
        if (ref->region == NULL || itypeGetTypeDcl(ref->region) == borrowRef || !regionReleaseActs(ref->region))
            return 0;
        INode *region = itypeGetTypeDcl(ref->region);
        if (siDeathRun(w, (INode *)regionMethod(ref->region, dealiasRefMethodName), region, DeathFinal)
                || siDeathRun(w, (INode *)regionMethod(ref->region, freeMethodName), region, DeathFinal))
            return 1;
        // The value dies with its last owner. Behind '+ ShapeKeeping', its death is held to
        // what the calls through it are (shapeKeepsVia)
        if (type->tag == VirtRefTag)
            return (ref->marks & RefMarkShapeKeeping) ? 0 : siDeathRun(w, NULL, type, DeathVirtual);
        return siDeathWalkType(w, ref->vtexp);
    }
    case ArrayTag:
        return siDeathWalkType(w, arrayElemType(type));
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (siDeathWalkType(w, *nodesp))
                return 1;
        }
        return 0;
    }
    case StructTag:
        return siDeathStruct(w, (StructNode *)type);
    default:
        return 0;
    }
}

int shapeEachDeath(INode *type, ShapeDeathFn fn, void *ctx) {
    SiDeathWalk w;
    w.fn = fn;
    w.ctx = ctx;
    w.visit = NULL;
    w.n = 0;
    return siDeathWalkType(&w, type);
}

static int siDeathNone(ShapeDeath *death, void *ctx) {
    (void)death;
    (void)ctx;
    return 0;
}

void shapeEachReached(INode *type, void (*visit)(INode *st, void *ctx), void *ctx) {
    SiDeathWalk w;
    w.fn = siDeathNone;
    w.ctx = ctx;
    w.visit = visit;
    w.n = 0;
    siDeathWalkType(&w, type);
}

static int siDeathAny(ShapeDeath *death, void *ctx) {
    (void)death;
    (void)ctx;
    return 1;
}

int shapeDeathRuns(INode *type) {
    return shapeEachDeath(type, siDeathAny, NULL);
}

static void siArenaVisit(INode *st, void *ctx) {
    if (st->tag == StructTag && ((StructNode *)st)->lends == LendsNoLoanMut)
        *(int *)ctx = 1;
}

int shapeOwnsArena(INode *type) {
    int found = 0;
    shapeEachReached(type, siArenaVisit, &found);
    return found;
}

int shapeEachHook(INode *reftype, int copy, ShapeDeathFn fn, void *ctx) {
    reftype = reftype ? itypeGetTypeDcl(reftype) : NULL;
    if (reftype == NULL || (reftype->tag != RefTag && reftype->tag != ArrayRefTag && reftype->tag != VirtRefTag))
        return 0;
    RefNode *ref = (RefNode *)reftype;
    if (ref->region == NULL || itypeGetTypeDcl(ref->region) == borrowRef || !regionIsOwning(ref->region))
        return 0;
    SiDeathWalk w;
    w.fn = fn;
    w.ctx = ctx;
    w.visit = NULL;
    w.n = 0;
    INode *region = itypeGetTypeDcl(ref->region);
    if (copy)
        return siDeathRun(&w, (INode *)regionMethod(ref->region, aliasRefMethodName), region, DeathFinal);
    return siDeathRun(&w, (INode *)regionMethod(ref->region, allocMethodName), region, DeathFinal)
        || siDeathRun(&w, (INode *)regionMethod(ref->region, initMethodName), region, DeathFinal);
}

// ---- Does a type change shape? ----------------------------------------------

static int siIsRecorded(StructNode *st);

// May a function of this signature store, through another parameter, a borrow of what its
// parameter 'k' (a reference) lends? That hands it out as a result does, so such a function
// lends from the type too: another parameter is a writable way to a place that can hold a
// borrow into what 'k' points at owns (itypeMayHoldBorrowOwned). Asked by the types,
// whatever lifetimes the signature names
static int siStoresOut(FnSigNode *sig, uint32_t k) {
    RefNode *from = (RefNode *)iexpGetTypeDcl(nodesGet(sig->parms, k));
    int readonly = !(permGetFlags(from->perm) & MayWrite);
    for (uint32_t j = 0; j < sig->parms->used; ++j) {
        INode *pt = iexpGetTypeDcl(nodesGet(sig->parms, j));
        if (j == k || pt == NULL || itypeWritableBorrowDepth(pt, 3) == 0)
            continue;
        INode *into = pt->tag == RefTag && itypeGetTypeDcl(((RefNode *)pt)->region) == borrowRef
            ? ((RefNode *)pt)->vtexp : pt;
        if (itypeCarriesEndingBorrow(into) && itypeMayHoldBorrowOwned(into, from->vtexp, readonly, NULL, NULL))
            return 1;
    }
    return 0;
}

static void siMethod(FnDclNode *fn, int *lender, int *writer, int *sigpending, int *bodypending) {
    if (!(fn->flags & FlagMethFld))
        return;
    fnSigDemand(fn);
    if (fn->vtype == NULL || fn->vtype->tag != FnSigTag)
        return;
    // Its signature is checked once the declaration is under way
    if (!(fn->flags & (TypeChecked | TypeChecking))) {
        *sigpending = 1;
        return;
    }
    FnSigNode *sig = (FnSigNode *)fn->vtype;
    if (sig->parms->used == 0 || ((VarDclNode *)nodesGet(sig->parms, 0))->namesym != selfName)
        return;
    INode *selft = iexpGetTypeDcl(nodesGet(sig->parms, 0));
    if (selft->tag != RefTag)
        return;
    if ((sig->rettype && itypeCarriesBorrow(sig->rettype)) || siStoresOut(sig, 0))
        *lender = 1;
    // A value's own death frees its storage, and no borrow of it outlives that
    if (!(permGetFlags(((RefNode *)selft)->perm) & MayWrite) || fnDclIsInit(fn)
        || fn->namesym == finalName || fn->namesym == typeDropName || fn->namesym == enumFinalName)
        return;
    int answer = siParamWrites(fn, 0);
    if (answer == SiYes)
        *writer = 1;
    else if (answer == SiPending)
        *bodypending = 1;
}

// ---- The free functions of the type's own module ------------------------------
// A type's methods are not the only code that lends from it or changes it: a free
// function of its module (a function beside it, taking it by reference) may too.
// Other modules reach a type only through its public methods, which are read here,
// and its public fields, which a store through another name covers (shapeinfer.h).
// The search is bound to the type's own module: a function there that names the
// type as the target of a parameter's reference. Generic functions and generic
// types are not read (their bodies are only checked when instantiated).

// Does this parameter's type, written or checked, make a reference to 'st'?
static int siParmRefersTo(VarDclNode *parm, StructNode *st) {
    INode *t = parm->vtype;
    if (t == NULL || t->tag != RefTag)
        return 0;
    t = ((RefNode *)t)->vtexp;
    return t != NULL && isTypeNode(t) && itypeGetTypeDcl(t) == (INode *)st;
}

// Call 'fn' on each free function of the module 'st' is declared in that takes it by reference
static void siEachFree(StructNode *st, void (*fn)(FnDclNode *, void *), void *ctx) {
    INode *owner = inodeGetOwner((INode *)st);
    if (owner == NULL || owner->tag != ModuleTag || st->genericinfo != NULL || dclIsInstance((INode *)st))
        return;
    Nodes *nodes = ((ModuleNode *)owner)->nodes;
    if (nodes == NULL)
        return;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(nodes, cnt, nodesp)) {
        if ((*nodesp)->tag != FnDclTag)
            continue;
        FnDclNode *f = (FnDclNode *)*nodesp;
        if ((f->flags & FlagMethFld) || f->genericinfo != NULL || f->vtype == NULL || f->vtype->tag != FnSigTag)
            continue;
        Nodes *parms = ((FnSigNode *)f->vtype)->parms;
        for (uint32_t k = 0; parms && k < parms->used; ++k) {
            if (siParmRefersTo((VarDclNode *)nodesGet(parms, k), st)) {
                fn(f, ctx);
                break;
            }
        }
    }
}

typedef struct {
    StructNode *st;
    int *lender, *writer, *sigpending, *bodypending;
} SiFreeCtx;

static void siFreeFn(FnDclNode *fn, void *vc) {
    SiFreeCtx *c = (SiFreeCtx *)vc;
    // Its signature is checked once the declaration is under way
    if (!(fn->flags & (TypeChecked | TypeChecking))) {
        *c->sigpending = 1;
        return;
    }
    FnSigNode *sig = (FnSigNode *)fn->vtype;
    if (sig->rettype && itypeCarriesBorrow(sig->rettype))
        *c->lender = 1;
    for (uint32_t k = 0; !*c->lender && k < sig->parms->used; ++k) {
        if (siParmRefersTo((VarDclNode *)nodesGet(sig->parms, k), c->st) && siStoresOut(sig, k))
            *c->lender = 1;
    }
    if (!siVisible(fn))
        return;
    for (uint32_t k = 0; k < sig->parms->used; ++k) {
        INode *pt = iexpGetTypeDcl(nodesGet(sig->parms, k));
        if (pt == NULL || pt->tag != RefTag || itypeGetTypeDcl(((RefNode *)pt)->vtexp) != (INode *)c->st
                || !(permGetFlags(((RefNode *)pt)->perm) & MayWrite))
            continue;
        int answer = siParamWrites(fn, k);
        if (answer == SiYes)
            *c->writer = 1;
        else if (answer == SiPending)
            *c->bodypending = 1;
    }
}

static void siDemandFree(FnDclNode *fn, void *vc) {
    (void)vc;
    fnCallDemandCandidates((INode *)fn);
    fnBodyDemandReach(fn);
}

static int siInferStruct(StructNode *st) {
    int lender = 0, writer = 0, sigpending = 0, bodypending = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&st->nodelist, cnt, nodesp)) {
        INode *m = *nodesp;
        // The copy of a trait's inline default acts through the type's own methods, read
        // here, and is made only when a call reaches it (structIsInheritedInlineDefault)
        if (m->tag == FnDclTag && structIsInheritedInlineDefault(st, (FnDclNode *)m))
            continue;
        if (m->tag == FnDclTag)
            siMethod((FnDclNode *)m, &lender, &writer, &sigpending, &bodypending);
        else if (m->tag == FnOverloadDclTag) {
            INode **op;
            uint32_t oc;
            for (nodesFor(((FnOverloadDclNode *)m)->overloads, oc, op)) {
                if ((*op)->tag == FnDclTag)
                    siMethod((FnDclNode *)*op, &lender, &writer, &sigpending, &bodypending);
            }
        }
    }
    if (!(lender && writer)) {
        SiFreeCtx fc = { st, &lender, &writer, &sigpending, &bodypending };
        siEachFree(st, siFreeFn, &fc);
    }
    if (lender && writer)
        return SiYes;
    if (!sigpending && (!lender || !bodypending))
        return SiNo;
    return SiPending;
}

// Ask for every method of the type to be type checked: reaching a name does so,
// and this reaches them all. Only where nothing is mid-way through a layout, which
// members must wait for.
static void siDemandMethods(StructNode *st) {
    if (structLayoutInFlight())
        return;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&st->nodelist, cnt, nodesp)) {
        if ((*nodesp)->tag == FnDclTag && structIsInheritedInlineDefault(st, (FnDclNode *)*nodesp))
            continue;
        if ((*nodesp)->tag == FnDclTag || (*nodesp)->tag == FnOverloadDclTag) {
            fnCallDemandCandidates(*nodesp);
            fnBodyDemandReachAll(*nodesp);
        }
    }
    siEachFree(st, siDemandFree, NULL);
}

// A type of a package whose include file is read here, and not generic: its
// methods have no bodies in this compile, and the file said what the package's
// own compile found (incfile.c)
static int siIsRecorded(StructNode *st) {
    return st->lexer != NULL && (st->lexer->flags & LexLineMarks) && !dclIsInstance((INode *)st)
        && !(st->dclinfo.facts & DclActorGen);
}

// How many fields the struct has besides the tag
static uint32_t siPayloadFields(StructNode *st) {
    uint32_t count = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&st->fields, cnt, nodesp)) {
        if (!((*nodesp)->flags & IsTagField))
            ++count;
    }
    return count;
}

// An enum changes shape when one of its variants holds more than the fields they
// share: a reference narrowed into that variant is a borrow into the value, and
// storing another variant over it rereads the same bytes as other types. Nothing is
// read from its methods (those declared on it are copied into its variants): a
// store of the whole value is what reshapes it, asked wherever a borrow into it is
// held (reshape.h). An enum of bare names holds nothing to borrow.
static int siSumHasPayload(StructNode *st) {
    uint32_t common = siPayloadFields(st);
    if (st->derived == NULL)
        return 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(st->derived, cnt, nodesp)) {
        if ((*nodesp)->tag == StructTag && siPayloadFields((StructNode *)*nodesp) > common)
            return 1;
    }
    return 0;
}

static int siSettle(StructNode *st, int demand) {
    if (st->lends == LendsShapeChanging || st->shapeinf == ShapeYes)
        return SiYes;
    if (reshapeIsSum((INode *)st))
        return !(st->flags & TypeChecked) ? SiPending : siSumHasPayload(st) ? SiYes : SiNo;
    if (st->lends != LendsLoaned || st->shapeinf == ShapeNo || (st->flags & (TraitType | EnumType)))
        return SiNo;
    if (st->shapeinf == ShapeAsking || !(st->flags & TypeChecked))
        return SiPending;
    if (siIsRecorded(st)) {
        st->shapeinf = ShapeNo;
        return SiNo;
    }
    st->shapeinf = ShapeAsking;
    if (demand)
        siDemandMethods(st);
    int answer = siInferStruct(st);
    st->shapeinf = answer == SiYes ? ShapeYes : answer == SiNo ? ShapeNo : ShapeUnknown;
    return answer;
}

int shapeChanging(StructNode *st) {
    return siSettle(st, 0) != SiNo;
}

int shapeCollection(StructNode *st) {
    if (reshapeIsSum((INode *)st))
        return 0;
    int answer = siSettle(st, 0);
    if (answer == SiPending)
        ++shapeUnsettled;
    return answer == SiYes;
}

// A free function of the type's module that returns a borrow lends from it
static void siLendingFree(FnDclNode *fn, void *vc) {
    FnSigNode *sig = (FnSigNode *)fn->vtype;
    if (sig != NULL && sig->tag == FnSigTag && sig->rettype != NULL && itypeCarriesBorrow(sig->rettype))
        *(int *)vc = 1;
}

static void siMakeWriters(StructNode *st) {
    if (st->lends != LendsLoaned || (st->flags & (TraitType | EnumType)))
        return;
    int lender = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&st->nodelist, cnt, nodesp)) {
        FnDclNode *fn = (FnDclNode *)*nodesp;
        if (fn->tag != FnDclTag || !(fn->flags & FlagMethFld) || !(fn->flags & TypeChecked))
            continue;
        fnSigDemand(fn);
        if (fn->vtype->tag != FnSigTag)
            continue;
        FnSigNode *sig = (FnSigNode *)fn->vtype;
        if (sig->parms->used && iexpGetTypeDcl(nodesGet(sig->parms, 0))->tag == RefTag
                && ((sig->rettype && itypeCarriesBorrow(sig->rettype)) || siStoresOut(sig, 0)))
            lender = 1;
    }
    siEachFree(st, siLendingFree, &lender);
    if (!lender)
        return;
    for (nodelistFor(&st->nodelist, cnt, nodesp)) {
        FnDclNode *fn = (FnDclNode *)*nodesp;
        if (fn->tag != FnDclTag || fn->later == NULL || !(fn->flags & FlagMethFld))
            continue;
        fnSigDemand(fn);
        if (fn->vtype->tag != FnSigTag || fnDclIsInit(fn) || structIsInheritedInlineDefault(st, fn))
            continue;
        FnSigNode *sig = (FnSigNode *)fn->vtype;
        if (sig->parms->used == 0)
            continue;
        INode *selft = iexpGetTypeDcl(nodesGet(sig->parms, 0));
        if (selft->tag == RefTag && (permGetFlags(((RefNode *)selft)->perm) & MayWrite))
            fnBodyDemandReach(fn);
    }
}

// Every type a walk could meet from this one: what it refers to, its fields' and
// its variants' types. Each struct is done once, its members being checked
static void siMakeWritersFor(INode *type, int depth) {
    if (type == NULL || depth > 24)
        return;
    INode *dcl = itypeGetTypeDcl(type);
    if (dcl == NULL)
        return;
    switch (dcl->tag) {
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        siMakeWritersFor(((RefNode *)dcl)->vtexp, depth + 1);
        break;
    case PtrTag:
        siMakeWritersFor(((StarNode *)dcl)->vtexp, depth + 1);
        break;
    case ArrayTag:
        if (((ArrayNode *)dcl)->elems && ((ArrayNode *)dcl)->elems->used)
            siMakeWritersFor(nodesGet(((ArrayNode *)dcl)->elems, 0), depth + 1);
        break;
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)dcl)->elems, cnt, nodesp))
            siMakeWritersFor(*nodesp, depth + 1);
        break;
    }
    case StructTag: {
        StructNode *st = (StructNode *)dcl;
        if (st->writersmade || !(st->flags & TypeChecked) || st->genericinfo != NULL)
            return;
        st->writersmade = 1;
        siMakeWriters(st);
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&st->fields, cnt, nodesp))
            siMakeWritersFor(((IExpNode *)*nodesp)->vtype, depth + 1);
        if (st->derived) {
            for (nodesFor(st->derived, cnt, nodesp))
                siMakeWritersFor(*nodesp, depth + 1);
        }
        break;
    }
    default:
        break;
    }
}

static int siMakeWritersNode(INode *node, void *vc) {
    (void)vc;
    if (isExpNode(node) && ((IExpNode *)node)->vtype != NULL)
        siMakeWritersFor(((IExpNode *)node)->vtype, 0);
    return 0;
}

// A loan walk asks whether a type is shape-changing and can make no body
// (fnbody.h). So before one, for every type it could meet, the bodies the answer
// reads are made: those of an instance's methods that may write it, where a
// method lends from it, and what they call
static void siPrepareWalk(FnDclNode *fn) {
    if (fnBodyAll || fnBodyFlowing)
        return;
    INode **parmp;
    uint32_t cnt;
    for (nodesFor(((FnSigNode *)fn->vtype)->parms, cnt, parmp))
        siMakeWritersFor(((IExpNode *)*parmp)->vtype, 0);
    siVisit(fn->value, siMakeWritersNode, NULL);
}

int shapeRecordable(StructNode *st) {
    if (st->lends != LendsLoaned || (st->flags & (TraitType | EnumType)) || dclIsInstance((INode *)st)
        || siIsRecorded(st))
        return 0;
    return siSettle(st, 0) == SiYes;
}

// ---- Settling what a loan walk will ask --------------------------------------

#define SiNeedMax 32

typedef struct {
    StructNode *need[SiNeedMax];
    int nneed;
} SiNeeds;

// A call that returns a borrow, or may store one through an argument, handed a
// reference to a type that declares nothing about its shape: the loan walk asks
// (pwCall) whether it is shape-changing
static void siNeedAdd(SiNeeds *needs, INode *recvtype) {
    INode *container = recvtype->tag == RefTag ? itypeGetTypeDcl(((RefNode *)recvtype)->vtexp) : NULL;
    if (container == NULL || container->tag != StructTag || ((StructNode *)container)->lends != LendsLoaned)
        return;
    for (int i = 0; i < needs->nneed; ++i) {
        if (needs->need[i] == (StructNode *)container)
            return;
    }
    if (needs->nneed < SiNeedMax)
        needs->need[needs->nneed++] = (StructNode *)container;
}

static int siNeedNode(INode *node, void *vc) {
    if (node->tag != FnCallTag)
        return 0;
    SiNeeds *needs = (SiNeeds *)vc;
    FnCallNode *call = (FnCallNode *)node;
    if (call->args == NULL || call->args->used == 0)
        return 0;
    FnSigNode *sig = NULL;
    if (isNameUseNode(call->objfn) && ((NameUseNode *)call->objfn)->dclnode != NULL
            && ((NameUseNode *)call->objfn)->dclnode->tag == FnDclTag)
        sig = (FnSigNode *)((FnDclNode *)((NameUseNode *)call->objfn)->dclnode)->vtype;
    // A call through a function value is judged by the value's function type
    else if (isExpNode(call->objfn))
        sig = (FnSigNode *)iexpGetDerefTypeDcl(call->objfn);
    if (sig == NULL || sig->tag != FnSigTag)
        return 0;
    int returns = sig->rettype != NULL && itypeCarriesBorrow(sig->rettype);
    // A call lends from each reference it is handed, a method's receiver and its other
    // arguments alike (flowpath.c, pwLentArg)
    for (uint32_t i = 0; i < call->args->used; ++i) {
        if (returns || flowCallMayStore(call, sig, i))
            siNeedAdd(needs, iexpGetTypeDcl(nodesGet(call->args, i)));
    }
    return 0;
}

int shapeWalkReady(FnDclNode *fn, int maydefer) {
    siPrepareWalk(fn);
    SiNeeds needs;
    needs.nneed = 0;
    siVisit(fn->value, siNeedNode, &needs);
    int settled = 1;
    for (int i = 0; i < needs.nneed; ++i) {
        if (siSettle(needs.need[i], 1) == SiPending)
            settled = 0;
    }
    return settled || !maydefer;
}

// ---- Walks that waited ---------------------------------------------------------

typedef struct {
    FnDclNode *fn;
    int drops;
    int seams;
    uint32_t globals;   // how many globals the walk could ask about where it was put off
} SiDeferred;

static SiDeferred *siQueue = NULL;
static uint32_t siQueueUsed = 0;
static uint32_t siQueueCap = 0;

void shapeWalkDefer(FnDclNode *fn, int drops, int seams) {
    if (siQueueUsed == siQueueCap) {
        SiDeferred *old = siQueue;
        siQueueCap = siQueueCap ? siQueueCap * 2 : 64;
        siQueue = (SiDeferred *)memAllocBlk(siQueueCap * sizeof(SiDeferred));
        if (old)
            memcpy(siQueue, old, siQueueUsed * sizeof(SiDeferred));
    }
    siQueue[siQueueUsed].fn = fn;
    siQueue[siQueueUsed].drops = drops;
    siQueue[siQueueUsed].seams = seams;
    siQueue[siQueueUsed].globals = reshapeGlobalCount();
    ++siQueueUsed;
}

// A function this one calls by name that was never asked for, because a call was
// lowered straight to it (a folded method of a lent body: 'conns.len()' is
// 'conns.view().len()'): its body is checked now, so what a call of it does can be
// read (reshape.h)
static void siDemandDying(FnDclNode *fn, void *vc) {
    (void)vc;
    fnBodyDemandReach(fn);
}

static int siDemandCallee(INode *node, void *vc) {
    (void)vc;
    // What a release here runs is read as a callee is
    shapeDeathFns(node, siDemandDying, NULL);
    if (node->tag != FnCallTag || !isNameUseNode(((FnCallNode *)node)->objfn))
        return 0;
    INode *fn = ((NameUseNode *)((FnCallNode *)node)->objfn)->dclnode;
    if (fn != NULL && fn->tag == FnDclTag && siVisible((FnDclNode *)fn)) {
        if (!(fn->flags & (TypeChecked | TypeChecking)))
            fnCallDemandCandidates(fn);
        // Bodies not made yet, the callee's and what it calls in turn (fnbody.h)
        fnBodyDemandReach((FnDclNode *)fn);
    }
    return 0;
}

void shapeDemandCallees(FnDclNode *fn) {
    if (structLayoutInFlight())
        return;
    siVisit(fn->value, siDemandCallee, NULL);
    FnSigNode *sig = (FnSigNode *)fn->vtype;
    for (uint32_t i = 0; i < sig->parms->used; ++i)
        shapeDeathFns(nodesGet(sig->parms, i), siDemandDying, NULL);
}

typedef struct {
    void (*add)(FnDclNode *fn, void *ctx);
    void *ctx;
} SiDeathFns;

static int siDeathFn(ShapeDeath *death, void *vd) {
    SiDeathFns *d = (SiDeathFns *)vd;
    if (death->kind == DeathFinal)
        d->add(death->final, d->ctx);
    return 0;
}

void shapeDeathFns(INode *node, void (*add)(FnDclNode *fn, void *ctx), void *ctx) {
    SiDeathFns d = { add, ctx };
    switch (node->tag) {
    case VarDclTag:
        shapeEachDeath(((VarDclNode *)node)->vtype, siDeathFn, &d);
        return;
    case TempTag:
        shapeEachDeath(((TempNode *)node)->vtype, siDeathFn, &d);
        return;
    case AssignTag:
        if (((AssignNode *)node)->lval->tag != VTupleTag)
            shapeEachDeath(((IExpNode *)((AssignNode *)node)->lval)->vtype, siDeathFn, &d);
        return;
    case AllocateTag:
        shapeEachHook(((IExpNode *)node)->vtype, 0, siDeathFn, &d);
        return;
    case RefCountTag:
        shapeEachHook(((IExpNode *)((RefCountNode *)node)->exp)->vtype, 1, siDeathFn, &d);
        return;
    case FnCallTag:
    {
        INode *objfn = ((FnCallNode *)node)->objfn;
        INode *typearg = NULL;
        INode *dcl = isNameUseNode(objfn) ? ((NameUseNode *)objfn)->dclnode : NULL;
        if (dcl && dcl->tag == FnDclTag && siIntrinsicOf((FnDclNode *)dcl, &typearg) == FinalizeIntrinsic)
            shapeEachDeath(typearg, siDeathFn, &d);
        return;
    }
    default:
        return;
    }
}

void shapeWalkDeferred(void) {
    // A walk made may check a method on the way, which queues another
    for (uint32_t i = 0; i < siQueueUsed; ++i) {
        FnDclNode *fn = siQueue[i].fn;
        int drops = siQueue[i].drops;
        int seams = siQueue[i].seams;
        shapeWalkReady(fn, 0);
        shapeDemandCallees(fn);
        size_t svTimer = timerCurrent;
        if (timerFine)
            timerBegin(FlowTimer);
        // Nothing is checked later: an answer not settled now is taken as yes
        flowWalkFinal = 1;
        ++fnBodyFlowing;
        // Of the globals it would have asked about where it was put off, so the
        // answer does not depend on when the walk is made: a library's body is
        // not asked about the globals of the modules that import it
        uint32_t svglobals = reshapeGlobalLimit(siQueue[i].globals);
        siWalkLimited = 1;
        flowPathWalk(fn, 1, drops, seams);
        siWalkLimited = 0;
        reshapeGlobalLimit(svglobals);
        --fnBodyFlowing;
        flowWalkFinal = 0;
        if (drops)
            fn->releasesknown = 1;
        if (timerFine)
            timerBegin(svTimer);
    }
    siQueueUsed = 0;
}

// ---- Types that declare 'ShapeChanging' ----------------------------------------

static StructNode **siDeclared = NULL;
static uint32_t siDeclaredUsed = 0;
static uint32_t siDeclaredCap = 0;

void shapeDeclared(StructNode *st) {
    if (st->genericinfo != NULL || (st->flags & (TraitType | EnumType)))
        return;
    if (siDeclaredUsed == siDeclaredCap) {
        StructNode **old = siDeclared;
        siDeclaredCap = siDeclaredCap ? siDeclaredCap * 2 : 32;
        siDeclared = (StructNode **)memAllocBlk(siDeclaredCap * sizeof(StructNode *));
        if (old)
            memcpy(siDeclared, old, siDeclaredUsed * sizeof(StructNode *));
    }
    siDeclared[siDeclaredUsed++] = st;
}

void shapeDeclaredCheck(void) {
    for (uint32_t i = 0; i < siDeclaredUsed; ++i) {
        StructNode *st = siDeclared[i];
        // A package's include file carries the type without the bodies that
        // would show it; its own compile checked them
        if (siIsRecorded(st))
            continue;
        // A check on the declaration, which asks for no body: an instance's is
        // made only where every body is ('--allmethods', fnbody.h)
        if (!fnBodyAll && itypeInstanceTypeArgs((INode *)st) != NULL)
            continue;
        siDemandMethods(st);
        if (siInferStruct(st) == SiNo)
            errorMsgNode((INode *)st, ErrorShapeMark,
                "%s declares ShapeChanging, but the compiler finds nothing in its methods that makes it so: it is shape-changing when one method writes storage it owns (a pointer, or a field holding one) and one lends a borrow. A declaration only asserts what the compiler finds, so remove it, or make the methods say it.",
                &st->namesym->namestr);
    }
    siDeclaredUsed = 0;
}

// ---- '+ ShapeKeeping' ----------------------------------------------------------
// A virtual reference marked '+ ShapeKeeping' promises that a call through it
// reshapes nothing the caller holds a borrow into (shapeinfer.h). The question is
// reshape.c's, put to the value behind the reference where it becomes one: for each
// method the trait dispatches to, every shape-changing type and every owning
// reference its parameters (and, for a closure, the variables it borrows) reach by a
// writable path is asked of the method's body (SiModeType) as a call asks it of a
// callee: storing over an owner frees what it points at (reshapeIsOwner). Nothing is
// inferred anew; the coarse answer is the one a visible callee already gets.

typedef struct {
    INode *seen[1024];      // a struct, or an owning reference's type
    uint8_t shared[1024];   // reached through a reference that may write by a path others share
    // For a shared one: the field whose pointer or '&mut' made it shared, for the error text
    INode *viaOwner[1024];
    Name *viaField[1024];
    const char *viaKind[1024];
    INode *curOwner;        // the struct and field being walked
    Name *curField;
    INode *hopOwner;        // the field that made the path shared, once it is
    Name *hopField;
    const char *hopKind;
    int n;
    int full;
} SkWalk;

// Does a hop through this reference reach what it points at by a shared mutable path?
// A permission that writes and is not 'uni' (the one holder's): a '&mut', an owner
// that may be aliased and written. A read-only reference is no hop, but what it
// points at is still walked: Cone writes through a '&' of the value holding a '&mut'
static int skWritingHop(RefNode *ref) {
    if (ref->perm == NULL || ref->perm == unknownType)
        return 0;
    INode *perm = itypeGetTypeDcl(ref->perm);
    return perm != (INode *)uniPerm && (permGetFlags(ref->perm) & MayWrite) != 0;
}

// Add a struct or an owner's type to what the walk saw, once for each kind of path.
// Returns 0 when it was there already, or when there is no room left
static int skSee(INode *type, int shared, INode *viaOwner, Name *viaField, const char *viaKind, SkWalk *w) {
    for (int i = 0; i < w->n; ++i) {
        if (w->seen[i] == type && w->shared[i] == shared)
            return 0;
    }
    if (w->n >= 1024) {
        w->full = 1;
        return 0;
    }
    w->seen[w->n] = type;
    w->viaOwner[w->n] = viaOwner;
    w->viaField[w->n] = viaField;
    w->viaKind[w->n] = viaKind;
    w->shared[w->n++] = (uint8_t)shared;
    return 1;
}

// Every struct a type holds or reaches, once each by way of each kind of path:
// 'shared' is set once a reference that writes by a shared path has been passed.
// An owning reference at a place reached that way is listed too, by its type
// (reshapeOwnerCont): the place can be stored over, which frees what it owns
static void skCollect(INode *type, int shared, SkWalk *w) {
    if (type == NULL)
        return;
    switch (type->tag) {
    case NameUseTag:
        if (isTypeNode(type))
            skCollect(itypeGetTypeDcl(type), shared, w);
        return;
    case AliasDclTag:
        skCollect(((AliasDclNode *)type)->target, shared, w);
        return;
    case VirtRefTag:
    case RefTag:
    case ArrayRefTag:
    {
        RefNode *ref = (RefNode *)type;
        // An 'opaq' owner gives no way to what it points at, so no borrow is through it
        if (shared && type->tag != ArrayRefTag && ref->region != NULL && regionIsOwning(ref->region)
                && (ref->perm == NULL || ref->perm == unknownType || itypeGetTypeDcl(ref->perm) != (INode *)opaqPerm))
            skSee(reshapeOwnerCont(type), 1, w->curOwner, w->curField, "an owner", w);
        // What is behind a virtual reference is not known, and has no type to walk
        if (type->tag == VirtRefTag)
            return;
        int hop = !shared && skWritingHop(ref);
        INode *oo = w->hopOwner;
        Name *of = w->hopField;
        const char *ok = w->hopKind;
        if (hop) {
            w->hopOwner = w->curOwner;
            w->hopField = w->curField;
            w->hopKind = "a `&mut` field";
        }
        skCollect(((RefNode *)type)->vtexp, shared || hop, w);
        w->hopOwner = oo;
        w->hopField = of;
        w->hopKind = ok;
        return;
    }
    case PtrTag:
    {
        INode *oo = w->hopOwner;
        Name *of = w->hopField;
        const char *ok = w->hopKind;
        if (!shared) {
            w->hopOwner = w->curOwner;
            w->hopField = w->curField;
            w->hopKind = "a pointer field";
        }
        skCollect(((StarNode *)type)->vtexp, 1, w);
        w->hopOwner = oo;
        w->hopField = of;
        w->hopKind = ok;
        return;
    }
    case ArrayTag:
        skCollect(arrayElemType(type), shared, w);
        return;
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp))
            skCollect(*nodesp, shared, w);
        return;
    }
    case StructTag:
    {
        if (!skSee(type, shared, shared ? w->hopOwner : NULL, shared ? w->hopField : NULL,
                shared ? w->hopKind : NULL, w))
            return;
        INode **nodesp;
        uint32_t cnt;
        INode *saveOwner = w->curOwner;
        Name *saveField = w->curField;
        for (nodelistFor(&((StructNode *)type)->fields, cnt, nodesp)) {
            w->curOwner = type;
            w->curField = (*nodesp)->tag == FieldDclTag ? ((FieldDclNode *)*nodesp)->namesym : NULL;
            skCollect(((IExpNode *)*nodesp)->vtype, shared, w);
        }
        w->curOwner = saveOwner;
        w->curField = saveField;
        if (((StructNode *)type)->derived) {
            for (nodesFor(((StructNode *)type)->derived, cnt, nodesp))
                skCollect(*nodesp, shared, w);
        }
        return;
    }
    default:
        return;
    }
}

#define SkMax 512

// How each type skFrom put in 'out' was reached: the field whose pointer or '&mut'
// shared it, or the field that holds a listed owner (NULL when it was a parameter's
// own), read by skMethod just after skReached
static INode *skViaOwner[SkMax];
static Name *skViaField[SkMax];
static const char *skViaKind[SkMax];

// The shape-changing types and the owners' types a method's parameters reach by a path
// it may write by, and so share with whoever else holds the value. 'full' says too
// many to follow
static int skFrom(INode *start, int shared, INode **out, int n, int *full, int *pending) {
    static SkWalk skw;
    SkWalk *w = &skw;
    w->n = 0;
    w->full = 0;
    w->curOwner = w->hopOwner = NULL;
    w->curField = w->hopField = NULL;
    w->hopKind = NULL;
    skCollect(start, shared, w);
    if (w->full)
        *full = 1;
    for (int i = 0; i < w->n; ++i) {
        INode *cont = w->seen[i];
        if (!w->shared[i])
            continue;
        if (cont->tag == StructTag) {
            // Its methods are demanded (checked now if not yet), so the answer does not wait
            // on the order bodies happen to be checked in: a method copied into each variant
            // of an enum is one nothing else reaches
            int shaping = siSettle((StructNode *)cont, 1);
            if (shaping == SiNo)
                continue;
            // Whether it changes shape is not settled yet (a method of its module not
            // checked): asked again at the end of type check
            if (shaping == SiPending) {
                *pending = 1;
                continue;
            }
        }
        int dup = 0;
        for (int j = 0; j < n; ++j) {
            if (out[j] == cont)
                dup = 1;
        }
        if (dup)
            continue;
        if (n >= SkMax) {
            *full = 1;
            return n;
        }
        skViaOwner[n] = w->viaOwner[i];
        skViaField[n] = w->viaField[i];
        skViaKind[n] = w->viaKind[i];
        out[n++] = cont;
    }
    return n;
}

static int skReached(FnDclNode *meth, INode **out, int *full, int *pending) {
    FnSigNode *sig = (FnSigNode *)meth->vtype;
    int n = 0;
    for (uint32_t k = 0; k < sig->parms->used; ++k) {
        VarDclNode *parm = (VarDclNode *)nodesGet(sig->parms, k);
        INode *pt = iexpGetTypeDcl((INode *)parm);
        if (pt == NULL)
            continue;
        // The receiver's own state is its own; what it holds by reference is not. A
        // 'uni' reference is the one holder's, and a parameter held by value is owned:
        // neither makes what it holds shared (skCollect)
        INode *start = pt;
        if (pt->tag == RefTag && k == 0 && parm->namesym == selfName)
            start = itypeGetTypeDcl(((RefNode *)pt)->vtexp);
        n = skFrom(start, k == 0 && start != pt ? skOwnShared : 0, out, n, full, pending);
    }
    // A global is reachable from every function, and shared by every holder of it
    for (uint32_t g = 0; g < reshapeGlobalCount(); ++g) {
        INode *gt = reshapeGlobalAt(g)->vtype;
        if (gt == NULL || gt == unknownType)
            *pending = 1;
        else
            n = skFrom(gt, 1, out, n, full, pending);
    }
    return n;
}

// The methods of the trait a virtual reference dispatches to (structMakeVtable's
// choice), as the value 'impl' fills them
static int skMethods(StructNode *impl, StructNode *trait, FnDclNode **out, int max) {
    int n = 0;
    if (trait->callsig) {
        INode *want = namespaceFind(&trait->namespace, parensName);
        INode *binding = namespaceFind(&impl->namespace, parensName);
        FnDclNode *m = want && want->tag == FnDclTag && binding ? iNsTypeFindVrefMethod(binding, (FnDclNode *)want, NULL) : NULL;
        if (m)
            out[n++] = m;
        return n;
    }
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&trait->nodelist, cnt, nodesp)) {
        if ((*nodesp)->tag != FnDclTag || !((*nodesp)->flags & FlagMethFld) || structIsWholeEnumMethod(*nodesp))
            continue;
        FnDclNode *meth = (FnDclNode *)*nodesp;
        if ((meth->value && (meth->genericinfo || meth->where || (meth->flags & FlagInline))) || inodeIsPrivate((INode *)meth))
            continue;
        INode *binding = namespaceFind(&impl->namespace, meth->namesym);
        FnDclNode *m = binding ? iNsTypeFindVrefMethod(binding, meth, NULL) : NULL;
        if (m && n < max)
            out[n++] = m;
    }
    return n;
}

typedef struct {
    StructNode *impl;
    StructNode *trait;
    uint8_t answer;         // ShapeKeepsYes or ShapeKeepsNo, once settled
    char *why;
    FnDclNode *fn;          // a deferred reference to a plain function (shapeKeepFnRef), then 'impl' is NULL
    INode *errnode;         // ... and where the refusal is reported
    char wanted[160];       // ... and the reference type as it is written
} SkMemo;

static SkMemo *skMemo = NULL;
static uint32_t skMemoUsed = 0;
static uint32_t skMemoCap = 0;
static SkMemo *skDeferred = NULL;
static uint32_t skDeferredUsed = 0;
static uint32_t skDeferredCap = 0;

static void skPush(SkMemo **list, uint32_t *used, uint32_t *cap, StructNode *impl, StructNode *trait, int answer, char *why) {
    if (*used == *cap) {
        SkMemo *old = *list;
        *cap = *cap ? *cap * 2 : 16;
        *list = (SkMemo *)memAllocBlk(*cap * sizeof(SkMemo));
        if (old)
            memcpy(*list, old, *used * sizeof(SkMemo));
    }
    SkMemo *m = &(*list)[(*used)++];
    m->impl = impl;
    m->trait = trait;
    m->answer = (uint8_t)answer;
    m->why = why;
    m->fn = NULL;
    m->errnode = NULL;
    m->wanted[0] = '\0';
}

static char *skDup(const char *s) {
    size_t len = strlen(s) + 1;
    char *copy = (char *)memAllocBlk(len);
    memcpy(copy, s, len);
    return copy;
}

// What the method does that reshapes, in words: the node the question stopped at, the
// method that reshapes (named with its type) and the field path the type was reached by
static void skSay(FnDclNode *meth, StructNode *impl, INode *cont, INode *hit, INode *viaOwner, Name *viaField, const char *viaKind, char *buf, size_t size) {
    ClosureInfo *closure = impl ? closureOfStruct((INode *)impl) : NULL;
    char who[200];
    if (closure)
        snprintf(who, sizeof(who), "this closure");
    else if (impl)
        snprintf(who, sizeof(who), "%s's `%s`", &impl->namesym->namestr, &meth->namesym->namestr);
    else
        snprintf(who, sizeof(who), "the function `%s`", &meth->namesym->namestr);
    // 'cont' is a shape-changing struct, or an owner's type: a store over an owner frees
    // what it points at
    int isowner = reshapeIsOwner(cont);
    const char *contName = !isowner && ((StructNode *)cont)->namesym ? &((StructNode *)cont)->namesym->namestr : "collection";
    char does[300];
    if (isowner) {
        char spelled[200] = "";
        itypeSpellCat(spelled, sizeof(spelled), cont, 0);
        snprintf(does, sizeof(does), "stores over an owner of type `%s`", spelled);
    }
    else
        snprintf(does, sizeof(does), "reshapes `%s` storage", contName);
    char what[600];
    if (hit && hit->tag == FnCallTag && isNameUseNode(((FnCallNode *)hit)->objfn)) {
        NameUseNode *callee = (NameUseNode *)((FnCallNode *)hit)->objfn;
        INode *owner = callee->dclnode ? inodeGetOwner(callee->dclnode) : NULL;
        if (owner && owner->tag == StructTag && ((StructNode *)owner)->namesym)
            snprintf(what, sizeof(what), "calls `%s.%s` (line %u), which %s",
                &((StructNode *)owner)->namesym->namestr, &callee->namesym->namestr, hit->linenbr, does);
        else
            snprintf(what, sizeof(what), "calls `%s` (line %u), which %s",
                &callee->namesym->namestr, hit->linenbr, does);
    }
    else if (hit && (hit->tag == AssignTag || hit->tag == SwapTag) && isowner)
        snprintf(what, sizeof(what), "%s (line %u)", does, hit->linenbr);
    else if (hit && (hit->tag == AssignTag || hit->tag == SwapTag))
        snprintf(what, sizeof(what), "stores over a place (line %u) in `%s` storage", hit->linenbr, contName);
    else
        snprintf(what, sizeof(what), "%s", does);
    char path[300];
    if (viaOwner && viaOwner->tag == StructTag && ((StructNode *)viaOwner)->namesym && viaField)
        snprintf(path, sizeof(path), "reached through `%s.%s` (%s)", &((StructNode *)viaOwner)->namesym->namestr, &viaField->namestr, viaKind ? viaKind : "a field");
    else
        snprintf(path, sizeof(path), "reached through a shared mutable path (a `&mut` parameter, a variable it borrows or holds by reference, or a global)");
    snprintf(buf, size, "%s %s %s, %s", who, what, path,
        isowner ? "which frees what that owner owns, maybe what the caller holds a borrow into"
            : "which could be a collection the caller holds a borrow into");
}

// Why what siHeldWalk found refuses 'fn''s value
static void skSayHeld(FnDclNode *fn, StructNode *impl, SiHeldWalk *w, char *buf, size_t size) {
    char who[200];
    if (impl && closureOfStruct((INode *)impl))
        snprintf(who, sizeof(who), "this closure");
    else if (impl)
        snprintf(who, sizeof(who), "%s's `%s`", &impl->namesym->namestr, &fn->namesym->namestr);
    else
        snprintf(who, sizeof(who), "the function `%s`", &fn->namesym->namestr);
    char in[200] = "";
    if (w->sitefn != fn)
        snprintf(in, sizeof(in), ", in `%s`,", &w->sitefn->namesym->namestr);
    // Found in what an include file records of a body it leaves out
    if (w->imported) {
        snprintf(buf, size, "%s%s runs `%s` (line %u), whose include file records that it writes through, or lets die, a virtual reference it holds that is not marked `+ ShapeKeeping`: that code is not read here, and could reshape anything it holds, which could be a collection the caller holds a borrow into",
            who, in, &w->imported->namesym->namestr, w->site->linenbr);
        return;
    }
    FnCallNode *call = w->site->tag == FnCallTag && (w->site->flags & FlagVDisp) ? (FnCallNode *)w->site : NULL;
    char what[500];
    if (call) {
        INode *dcl = isNameUseNode(call->objfn) ? ((NameUseNode *)call->objfn)->dclnode : NULL;
        INode *owner = dcl ? inodeGetOwner(dcl) : NULL;
        if (owner && owner->tag == StructTag && ((StructNode *)owner)->namesym && ((NameUseNode *)call->objfn)->namesym != parensName)
            snprintf(what, sizeof(what), "calls `%s.%s` (line %u), which may write through its `self`, on a virtual reference it holds that is not marked `+ ShapeKeeping`",
                &((StructNode *)owner)->namesym->namestr, &((NameUseNode *)call->objfn)->namesym->namestr, call->linenbr);
        else
            snprintf(what, sizeof(what), "calls (line %u) a closure reference it holds that is not marked `+ ShapeKeeping`", call->linenbr);
    }
    else
        snprintf(what, sizeof(what), "lets a virtual reference not marked `+ ShapeKeeping` die (line %u), which runs the `final` of what is behind it", w->site->linenbr);
    snprintf(buf, size, "%s%s %s: that code is not read here, and could reshape anything it holds, which could be a collection the caller holds a borrow into",
        who, in, what);
}

// What an include file records of 'fn', a function it cuts to 'extern' (incRecordHeld): does the
// held walk find a write through, or a drop of, a virtual reference held, in its body or what it
// runs? Bit 0: whatever the caller hands in; bit k+1: when parameter k is held. Each finding
// depends on at most one parameter being held, so a walk with every parameter held that finds
// nothing means no record, and one that finds something is narrowed one parameter at a time
// (a walk with a set of parameters held finds something only if one of them alone, or none, does).
// Parameters past the 31st fold into bit 0
uint32_t shapeHeldRecord(FnDclNode *fn) {
    fnSigDemand(fn);
    if (!siVisible(fn) || fn->vtype == NULL || fn->vtype->tag != FnSigTag || !siBodyReady(fn))
        return 0;
    uint32_t nparms = ((FnSigNode *)fn->vtype)->parms->used;
    SiHeldWalk w;
    siHeldWalk(fn, 0xffffffffu, &w);
    if (!w.found && !w.pending)
        return 0;
    // A body the walk could not read is taken as one that writes: nothing later reads it
    uint32_t record = 0;
    siHeldWalk(fn, 0, &w);
    if (w.found || w.pending)
        record |= 1;
    for (uint32_t k = 0; k < nparms && k < 32 && !(record & 1); ++k) {
        siHeldWalk(fn, 1u << k, &w);
        if (w.found)
            record |= k < 31 ? 1u << (k + 1) : 1;
    }
    return record;
}

// Does 'fn' (a method of 'impl', else a plain function), or what it runs, call to write
// through, or let die, a virtual reference it holds that is not marked '+ ShapeKeeping'?
// 'reach': the value reaches a shape-changing type through a shared owner or global (skReached), so a call
// it makes that is not read (a function value, a read-only virtual, a named function handed on) is taken
// to reshape it (row 1707)
static int skHeld(FnDclNode *fn, StructNode *impl, char *why, size_t size, int final, int reach) {
    FnSigNode *sig = (FnSigNode *)fn->vtype;
    siHeldStrict = reach;
    // What the caller hands in is as unread as what the value holds: the call is made through a
    // '+ ShapeKeeping' reference, which promises nothing for a virtual reference given to it as an
    // argument, so every parameter is held, and a parameter marked '+ ShapeKeeping' promises for itself
    uint32_t held = sig->parms->used >= 32 ? 0xffffffffu : (1u << sig->parms->used) - 1;
    SiHeldWalk w;
    siHeldWalk(fn, held, &w);
    siHeldStrict = 0;
    if (w.found) {
        if (why)
            skSayHeld(fn, impl, &w, why, size);
        return ShapeKeepsNo;
    }
    if (!w.pending)
        return ShapeKeepsYes;
    if (final && why)
        snprintf(why, size, "`%s` could not be read", &fn->namesym->namestr);
    return final ? ShapeKeepsNo : ShapeKeepsPending;
}

// A global of a library is reachable from every function, as a global of this compile is (skReached),
// but it is known only by what an include file records ('@reshapes'). Does 'fn' run, through visible
// bodies, a function that records the reshape of a type through such a global? *key is the first.
// A body not read yet leaves it unsettled: *pending is set and the answer is no
static int skRecordedKey(FnDclNode *fn, const char **key, int *pending) {
    if (!shapeRecordKeysAny())
        return 0;
    SiRunsMemo *m = siRunsMemoOf(fn);
    if (m == NULL) {
        *pending = 1;
        return 0;
    }
    if (m->nkeys == 0)
        return 0;
    *key = m->keys[0];
    return 1;
}

static void skSayKey(FnDclNode *fn, StructNode *impl, const char *key, char *buf, size_t size) {
    char who[200];
    if (impl && closureOfStruct((INode *)impl))
        snprintf(who, sizeof(who), "this closure");
    else if (impl)
        snprintf(who, sizeof(who), "%s's `%s`", &impl->namesym->namestr, &fn->namesym->namestr);
    else
        snprintf(who, sizeof(who), "the function `%s`", &fn->namesym->namestr);
    snprintf(buf, size, "%s runs a function of a package whose include file records that it reshapes `%s` storage through a global of that package, which could be a collection the caller holds a borrow into",
        who, key);
}

// One function or method: does it reshape nothing its parameters (and what it holds)
// reach by a shared mutable path, and run no unread code through what it holds (skHeld)?
// 'impl' is the struct it is a method of, else NULL.
// 'final': no body will be checked later, so one not ready is taken as reshaping
static int skMethod(FnDclNode *meth, StructNode *impl, char *why, size_t size, int final) {
    if (!siVisible(meth)) {
        if (why && impl && siIsRecorded(impl))
            snprintf(why, size, "%s is a type of a package whose include file has no bodies, and does not record it as `ShapeKeeping`: a method of it reshapes a collection it reaches through a shared mutable path, or is code the compiler could not read when that package was compiled, so `%s` is assumed to reshape what it reaches",
                &impl->namesym->namestr, &meth->namesym->namestr);
        else if (why)
            snprintf(why, size, "%s `%s` is %s whose body the compiler cannot read here (an include file left it out, an extern, a function reference held in a variable or a virtual call), so it is assumed to reshape what it reaches",
                impl && closureOfStruct((INode *)impl) ? "this closure's" : impl ? (const char *)&impl->namesym->namestr : "the function",
                &meth->namesym->namestr, impl ? "a method" : "a function");
        return ShapeKeepsNo;
    }
    if (!siBodyReady(meth) && !structLayoutInFlight())
        fnCallDemandCandidates((INode *)meth);
    fnBodyDemandReach(meth);
    if (!siBodyReady(meth)) {
        if (final && why)
            snprintf(why, size, "`%s` could not be read", &meth->namesym->namestr);
        return final ? ShapeKeepsNo : ShapeKeepsPending;
    }
    int pending = 0;
    INode *reached[SkMax];
    int full = 0;
    int n = skReached(meth, reached, &full, &pending);
    INode *viaOwner[SkMax];
    Name *viaField[SkMax];
    const char *viaKind[SkMax];
    for (int i = 0; i < n; ++i) {
        viaOwner[i] = skViaOwner[i];
        viaField[i] = skViaField[i];
        viaKind[i] = skViaKind[i];
    }
    if (full) {
        if (why)
            snprintf(why, size, "`%s` reaches too many shape-changing types and owners to follow, so it is assumed to reshape one", &meth->namesym->namestr);
        return ShapeKeepsNo;
    }
    for (int i = 0; i < n; ++i) {
        siHitNode = NULL;
        int answer = siAsk(meth, 0, SiModeType, reached[i]);
        if (answer == SiYes) {
            if (why)
                skSay(meth, impl, reached[i], siHitNode, viaOwner[i], viaField[i], viaKind[i], why, size);
            return ShapeKeepsNo;
        }
        if (answer == SiPending)
            pending = 1;
    }
    const char *recorded;
    if (skRecordedKey(meth, &recorded, &pending)) {
        if (why)
            skSayKey(meth, impl, recorded, why, size);
        return ShapeKeepsNo;
    }
    if (pending && final) {
        if (why)
            snprintf(why, size, "`%s` could not be read", &meth->namesym->namestr);
        return ShapeKeepsNo;
    }
    int held = skHeld(meth, impl, why, size, final, n > 0 || pending);
    if (held != ShapeKeepsYes)
        return held;
    return pending ? ShapeKeepsPending : ShapeKeepsYes;
}

// The value behind such a reference dies through it too, running no method the trait
// names: each 'final' its death runs is held to what the methods are, but for what is
// the dying value's own (reshapeDeathReaches)
typedef struct {
    StructNode *impl;
    char *why;
    size_t size;
    int final;
    int answer;
} SkDying;

static int skDeathAsk(ShapeDeath *death, void *vc) {
    SkDying *d = (SkDying *)vc;
    FnDclNode *fn = death->final;
    // An arena whose types are not all known yet: asked again later
    if (death->kind == DeathUnsettled) {
        d->answer = d->final ? ShapeKeepsNo : ShapeKeepsPending;
        if (d->final && d->why)
            snprintf(d->why, d->size, "the types an arena it holds finalizes were not all known");
        return d->final;
    }
    // The value holds an owning virtual reference not marked '+ ShapeKeeping', which dies
    // with it: the 'final' of what is behind it is not read
    if (death->kind == DeathVirtual) {
        // A generator whose step is not checked yet is asked again later
        GenInfo *gen = death->self->tag == StructTag && yieldAny() ? yieldGenOfStruct(death->self) : NULL;
        if (gen && (gen->step == NULL || !siBodyReady(gen->step))) {
            d->answer = d->final ? ShapeKeepsNo : ShapeKeepsPending;
            if (d->final && d->why)
                snprintf(d->why, d->size, "its generator's body could not be read");
            return d->final;
        }
        d->answer = ShapeKeepsNo;
        if (d->why)
            snprintf(d->why, d->size, "%s holds a virtual reference not marked `+ ShapeKeeping`, which dies with it and runs the `final` of what is behind it: that code is not read here, and could reshape anything it holds, which could be a collection the caller holds a borrow into",
                d->impl && closureOfStruct((INode *)d->impl) ? "this closure" : d->impl && d->impl->namesym ? (const char *)&d->impl->namesym->namestr : "the value");
        return 1;
    }
    // An imported 'final' is judged by what its include file records of it, as it is held (the
    // dying value is its 'self')
    if (death->kind == DeathFinal && siBodiless(fn)) {
        if (!siRecordHits(fn, 1))
            return 0;
        d->answer = ShapeKeepsNo;
        if (d->why)
            snprintf(d->why, d->size, "`%s`'s `final` is of a package whose include file records that it writes through, or lets die, a virtual reference it holds that is not marked `+ ShapeKeeping`: that code is not read here, and could reshape anything it holds, which could be a collection the caller holds a borrow into",
                d->impl && d->impl->namesym ? (const char *)&d->impl->namesym->namestr : "the value");
        return 1;
    }
    if (death->kind != DeathFinal || !siVisible(fn))
        return 0;
    if (!siBodyReady(fn) && !structLayoutInFlight())
        fnCallDemandCandidates((INode *)fn);
    fnBodyDemandReach(fn);
    if (!siBodyReady(fn)) {
        d->answer = d->final ? ShapeKeepsNo : ShapeKeepsPending;
        if (d->final && d->why)
            snprintf(d->why, d->size, "`%s` could not be read", &fn->namesym->namestr);
        return d->final;
    }
    int pending = 0;
    INode *reached[SkMax];
    int full = 0;
    int n = skReached(fn, reached, &full, &pending);
    INode *viaOwner[SkMax];
    Name *viaField[SkMax];
    const char *viaKind[SkMax];
    for (int i = 0; i < n; ++i) {
        viaOwner[i] = skViaOwner[i];
        viaField[i] = skViaField[i];
        viaKind[i] = skViaKind[i];
    }
    for (int i = 0; i < n; ++i) {
        int beyond = (reshapeReach(death->self, reached[i], 1) & ReachSharedOwner) != 0;
        if (!beyond && !siGlobalsReach(fn, reached[i], &pending))
            continue;
        siHitNode = NULL;
        int answer = siAsk(fn, 0, beyond ? SiModeType : SiModeOut, reached[i]);
        if (answer == SiYes) {
            if (d->why)
                skSay(fn, d->impl, reached[i], siHitNode, viaOwner[i], viaField[i], viaKind[i], d->why, d->size);
            d->answer = ShapeKeepsNo;
            return 1;
        }
        if (answer == SiPending)
            pending = 1;
    }
    const char *recorded;
    if (skRecordedKey(fn, &recorded, &pending)) {
        if (d->why)
            skSayKey(fn, d->impl, recorded, d->why, d->size);
        d->answer = ShapeKeepsNo;
        return 1;
    }
    if (pending) {
        d->answer = d->final ? ShapeKeepsNo : ShapeKeepsPending;
        if (d->final && d->why)
            snprintf(d->why, d->size, "`%s` could not be read", &fn->namesym->namestr);
    }
    // Whatever the 'final' reaches: what is behind a virtual reference has captured what the
    // type does not show
    INode *fr[SkMax];
    int ffull = 0, fpending = 0;
    int fn_reach = skReached(fn, fr, &ffull, &fpending);
    int held = skHeld(fn, d->impl, d->why, d->size, d->final, fn_reach > 0 || ffull || fpending);
    if (held != ShapeKeepsYes)
        d->answer = held;
    return d->answer == ShapeKeepsNo;
}

static int skDeath(StructNode *impl, char *why, size_t size, int final) {
    SkDying dying = { impl, why, size, final, ShapeKeepsYes };
    shapeEachDeath((INode *)impl, skDeathAsk, &dying);
    return dying.answer;
}

static int skAsk(StructNode *impl, StructNode *trait, char *why, size_t size, int final) {
    // A trait with variants: a call may reach any of them
    if ((impl->flags & TraitType) && impl->derived) {
        INode **nodesp;
        uint32_t cnt;
        int pending = 0;
        for (nodesFor(impl->derived, cnt, nodesp)) {
            if ((*nodesp)->tag != StructTag)
                continue;
            int a = skAsk((StructNode *)*nodesp, trait, why, size, final);
            if (a == ShapeKeepsNo)
                return a;
            if (a == ShapeKeepsPending)
                pending = 1;
        }
        return pending ? ShapeKeepsPending : ShapeKeepsYes;
    }
    // A type of a package whose include file is read here: the file left the bodies
    // out, and says what the package's own compile found of them (shapeKeepRecordable)
    // A method of the trait that returns a borrow carried from its receiver
    int lends = 0;
    const char *lender = NULL;
    INode **tnodesp;
    uint32_t tcnt;
    for (nodelistFor(&trait->nodelist, tcnt, tnodesp)) {
        if ((*tnodesp)->tag != FnDclTag || !((*tnodesp)->flags & FlagMethFld))
            continue;
        FnSigNode *tsig = (FnSigNode *)((FnDclNode *)*tnodesp)->vtype;
        if (tsig && tsig->tag == FnSigTag && tsig->parms->used > 0 && tsig->rettype
                && ((VarDclNode *)nodesGet(tsig->parms, 0))->namesym == selfName
                && itypeCarriesEndingBorrow(tsig->rettype))
        {
            lends = 1;
            lender = (const char *)&((FnDclNode *)*tnodesp)->namesym->namestr;
        }
    }
    // The file recorded ShapeKeeping from the methods read without the trait's lends: a type it also
    // records as shape-changing (a method writes storage it owns, one lends a borrow of it) is refused
    // here where the package's own compile refuses it (skOwnShared, below)
    if (siIsRecorded(impl) && structDeclaresTrait(impl, shapeKeepingTrait)) {
        if (lends && impl->lends == LendsShapeChanging) {
            if (why)
                snprintf(why, size, "%s is a type of a package whose include file records it as `ShapeChanging` (a method of it reshapes storage it owns, which a borrow it lends points into), and `%s` of `%s` lends a borrow from its `self`, so a call through it could reshape what the caller holds a borrow into",
                    &impl->namesym->namestr, lender, &trait->namesym->namestr);
            return ShapeKeepsNo;
        }
        return ShapeKeepsYes;
    }
    FnDclNode *meths[24];
    int nmeths = skMethods(impl, trait, meths, 24);
    int pending = 0;
    int savedshared = skOwnShared;
    skOwnShared = lends;
    int refused = 0;
    for (int mi = 0; mi < nmeths; ++mi) {
        int a = skMethod(meths[mi], impl, why, size, final);
        if (a == ShapeKeepsNo) {
            refused = 1;
            break;
        }
        if (a == ShapeKeepsPending)
            pending = 1;
    }
    if (!refused) {
        int a = skDeath(impl, why, size, final);
        if (a == ShapeKeepsNo)
            refused = 1;
        else if (a == ShapeKeepsPending)
            pending = 1;
    }
    skOwnShared = savedshared;
    if (refused)
        return ShapeKeepsNo;
    return pending ? ShapeKeepsPending : ShapeKeepsYes;
}

// Does the include file record this type of the package as keeping the shape of what
// a caller borrows? Every method a trait could dispatch to (a public one with a
// 'self', not generic or inline: skMethods's choice) is asked as a virtual call asks
// it, wherever the trait is declared, and at least one must be there to record.
// A type whose source declares it already is as written
int shapeKeepRecordable(StructNode *st) {
    if ((st->flags & (TraitType | EnumType)) || st->genericinfo != NULL || dclIsInstance((INode *)st)
        || siIsRecorded(st) || structDeclaresTrait(st, shapeKeepingTrait))
        return 0;
    int found = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&st->nodelist, cnt, nodesp)) {
        if ((*nodesp)->tag != FnDclTag || !((*nodesp)->flags & FlagMethFld) || structIsWholeEnumMethod(*nodesp))
            continue;
        FnDclNode *meth = (FnDclNode *)*nodesp;
        // The drop the compiler gives a type that owns something (a String field) is no method a
        // trait dispatches to, and its body is not checked here: a value's own death frees its
        // storage and no borrow of it outlives that (as the flow check treats it)
        if (meth->namesym == typeDropName)
            continue;
        if (meth->genericinfo || meth->where || (meth->flags & FlagInline) || inodeIsPrivate((INode *)meth)
            || meth->vtype == NULL || meth->vtype->tag != FnSigTag)
            continue;
        FnSigNode *sig = (FnSigNode *)meth->vtype;
        if (sig->parms->used == 0 || ((VarDclNode *)nodesGet(sig->parms, 0))->namesym != selfName)
            continue;
        found = 1;
        if (skMethod(meth, st, NULL, 0, 1) != ShapeKeepsYes)
            return 0;
    }
    return found && skDeath(st, NULL, 0, 1) == ShapeKeepsYes;
}

int shapeKeepsVia(StructNode *impl, StructNode *trait, char *why, size_t size) {
    for (uint32_t i = 0; i < skMemoUsed; ++i) {
        if (skMemo[i].impl == impl && skMemo[i].trait == trait) {
            if (why && skMemo[i].answer == ShapeKeepsNo && skMemo[i].why)
                snprintf(why, size, "%s", skMemo[i].why);
            return skMemo[i].answer;
        }
    }
    char reason[900] = "";
    int answer = skAsk(impl, trait, reason, sizeof(reason), 0);
    if (answer != ShapeKeepsNo) {
        // Accepted, and asked again at the end of type check: a body may not have been
        // checked yet, and a global or a type that reshapes may be declared after it
        int seen = 0;
        for (uint32_t i = 0; i < skDeferredUsed; ++i) {
            if (skDeferred[i].impl == impl && skDeferred[i].trait == trait)
                seen = 1;
        }
        if (!seen)
            skPush(&skDeferred, &skDeferredUsed, &skDeferredCap, impl, trait, answer, NULL);
        if (answer == ShapeKeepsPending)
            return answer;
    }
    skPush(&skMemo, &skMemoUsed, &skMemoCap, impl, trait, answer, answer == ShapeKeepsNo ? skDup(reason) : NULL);
    if (why && answer == ShapeKeepsNo)
        snprintf(why, size, "%s", reason);
    return answer;
}

// The end of type check: the values accepted while a body they read was not checked
void shapeKeepDeferred(void) {
    // A body that failed its own check cannot be read, and says why itself
    if (errors > 0)
        skDeferredUsed = 0;
    for (uint32_t i = 0; i < skDeferredUsed; ++i) {
        StructNode *impl = skDeferred[i].impl;
        char reason[900] = "";
        if (skDeferred[i].fn) {
            if (skMethod(skDeferred[i].fn, NULL, reason, sizeof(reason), 1) == ShapeKeepsNo)
                errorMsgNode(skDeferred[i].errnode, ErrorNotShapeKeeping,
                    "`%s` says a call through it keeps the shape of what the caller has borrowed, and %s. Leave '+ ShapeKeeping' off, which ends the caller's borrows into a collection at the call, or don't reshape it there.",
                    skDeferred[i].wanted, reason);
            continue;
        }
        if (skAsk(impl, skDeferred[i].trait, reason, sizeof(reason), 1) == ShapeKeepsNo) {
            char wanted[200];
            snprintf(wanted, sizeof(wanted), "%s", &skDeferred[i].trait->namesym->namestr);
            errorMsgNode((INode *)impl, ErrorNotShapeKeeping,
                "A reference marked `+ ShapeKeeping` to `%s` says calls through it reshape nothing the caller holds a borrow into, and %s: %s.",
                wanted, impl->namesym ? &impl->namesym->namestr : "this value", reason);
        }
    }
    skDeferredUsed = 0;
}

// The last value refused for a '+ ShapeKeeping' reference while a call's candidates were tried
static StructNode *skRefusedImpl = NULL;
static StructNode *skRefusedTrait = NULL;

void shapeRefusedClear(void) {
    skRefusedImpl = NULL;
    skRefusedTrait = NULL;
}

void shapeRefusedNote(StructNode *impl, StructNode *trait) {
    skRefusedImpl = impl;
    skRefusedTrait = trait;
}

int shapeRefusedReport(INode *at) {
    if (skRefusedImpl == NULL)
        return 0;
    char reason[900] = "";
    shapeKeepsVia(skRefusedImpl, skRefusedTrait, reason, sizeof(reason));
    errorMsgNode(at, ErrorNotShapeKeeping,
        "No candidate takes this argument: a reference marked `+ ShapeKeeping` to `%s` says calls through it reshape nothing the caller holds a borrow into, and %s: %s.",
        skRefusedTrait->namesym ? &skRefusedTrait->namesym->namestr : "the trait",
        skRefusedImpl->namesym ? &skRefusedImpl->namesym->namestr : "this value", reason);
    shapeRefusedClear();
    return 1;
}

// A reference to a plain function, '&growWorld', made a virtual reference marked
// '+ ShapeKeeping' (iexp.c): the reference's type carries only the signature, so the
// function is read off the expression. A reference the compiler cannot trace to a
// function (a parameter holding a function reference) is refused: its code is unseen
void shapeKeepFnRef(INode *from, INode *to) {
    INode *todcl = itypeGetTypeDcl(to);
    if (todcl->tag != VirtRefTag || !(((RefNode *)todcl)->marks & RefMarkShapeKeeping))
        return;
    INode *fromtype = isExpNode(from) ? iexpGetTypeDcl(from) : NULL;
    if (fromtype == NULL || fromtype->tag != RefTag || itypeGetTypeDcl(((RefNode *)fromtype)->vtexp)->tag != FnSigTag)
        return;
    char wanted[300] = "";
    itypeSpellCat(wanted, sizeof(wanted), todcl, 0);
    INode *e = from;
    while (e->tag == CastTag && !(e->flags & FlagConvert))
        e = ((CastNode *)e)->exp;
    if (e->tag == BorrowTag || e->tag == ArrayBorrowTag)
        e = ((RefNode *)e)->vtexp;
    INode *dcl = isNameUseNode(e) ? ((NameUseNode *)e)->dclnode : NULL;
    if (dcl == NULL || dcl->tag != FnDclTag) {
        errorMsgNode(from, ErrorNotShapeKeeping,
            "`%s` says a call through it keeps the shape of what the caller has borrowed, and the compiler cannot tell what function this reference holds, so it is assumed to reshape what it reaches. Pass the function by name, '&name', or a closure.",
            wanted);
        return;
    }
    char reason[900] = "";
    int answer = skMethod((FnDclNode *)dcl, NULL, reason, sizeof(reason), 0);
    if (answer == ShapeKeepsNo)
        errorMsgNode(from, ErrorNotShapeKeeping,
            "`%s` says a call through it keeps the shape of what the caller has borrowed, and %s. Leave '+ ShapeKeeping' off, which ends the caller's borrows into a collection at the call, or don't reshape it there.",
            wanted, reason);
    else {
        // Accepted, and asked again at the end of type check (shapeKeepsVia)
        skPush(&skDeferred, &skDeferredUsed, &skDeferredCap, NULL, NULL, answer, NULL);
        SkMemo *m = &skDeferred[skDeferredUsed - 1];
        m->fn = (FnDclNode *)dcl;
        m->errnode = from;
        snprintf(m->wanted, sizeof(m->wanted), "%s", wanted);
    }
}

int shapeKeepingCall(FnCallNode *call) {
    if (!(call->flags & FlagVDisp) || call->args == NULL || call->args->used == 0)
        return 0;
    INode *t = iexpGetTypeDcl(nodesGet(call->args, 0));
    return t != NULL && t->tag == VirtRefTag && (((RefNode *)t)->marks & RefMarkShapeKeeping) != 0;
}
