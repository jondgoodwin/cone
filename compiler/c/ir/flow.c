/** The Data Flow analysis pass
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "ir.h"

#include <assert.h>
#include <memory.h>
#include <stdio.h>

// Is this expression a borrowed reference -- one that does not own what it
// points at? Its permission does not matter: a '&uni' is the only path to its
// value while it lives, but the value still belongs to the place it borrows.
static int flowIsBorrowedRef(INode *exp) {
    RefNode *reftype = (RefNode *)iexpGetTypeDcl(exp);
    return (reftype->tag == RefTag || reftype->tag == ArrayRefTag || reftype->tag == VirtRefTag)
        && itypeGetTypeDcl(reftype->region) == borrowRef;
}

// The value a match binds this variable to -- the matched value, which the
// match holds in a variable of its own -- or NULL for any other variable.
// 'case let Circle(c)' binds 'c' to the matched value converted to its variant,
// which is the same value under the variant's name, not a second one: the
// matched value's variable owns it, and is what releases it as its scope ends,
// as the enum, so that whichever arm runs it is finalized once. So the binding
// is never released itself; moving it moves the matched value, and handing it
// back hands back the matched value.
INode *flowMatchBound(INode *var) {
    if (var->tag != VarDclTag)
        return NULL;
    INode *value = ((VarDclNode *)var)->value;
    if (value == NULL || value->tag != CastTag || !(value->flags & FlagMatchBind))
        return NULL;
    INode *matched = ((CastNode *)value)->exp;
    return isNameUseNode(matched) && isExpNode(matched) ? matched : NULL;
}

// Does a match's binding name the matched value's own storage? A binding by
// value (a variant struct of a matched enum) does: code generation gives it
// the matched value's variable's storage, read through the variant's layout
// as the conversion reads it, so a swap or a store into the binding changes
// the value that variable releases. A binding by reference holds a copy of
// the matched reference.
int flowMatchInPlace(VarDclNode *var) {
    INode *matched = flowMatchBound((INode *)var);
    if (matched == NULL)
        return 0;
    INode *matchdcl = ((NameUseNode *)matched)->dclnode;
    return matchdcl->tag == VarDclTag && !(matchdcl->flags & FlagStatic)
        && iexpGetTypeDcl(matched)->tag == StructTag
        && itypeGetTypeDcl(var->vtype)->tag == StructTag;
}

// Is this expression a shared owner -- an owning reference that other holders
// may be sharing? An owning reference that may be aliased ('Rc[mut, T]', 'Rc[imm, T]',
// 'Rc[ro, T]', and every 'Rc' form but 'Rc[uni, T]') is one of possibly many holders
// counting the same value, so it does not solely own it. An owning reference
// that is a move type -- a 'uni' one, or any in the 'Move' region 'Uni' -- is
// the only holder, and may give the value up. One into a region that is
// neither counted nor 'Move' -- a collector's -- is shared freely, and is
// refused too.
static int flowIsSharedOwner(INode *exp) {
    INode *reftype = iexpGetTypeDcl(exp);
    return (reftype->tag == RefTag || reftype->tag == VirtRefTag)
        && itypeGetTypeDcl(((RefNode *)reftype)->region) != borrowRef
        && !itypeIsMove(reftype);
}

// Refuse a move out through a reference that does not solely own what it points
// at, or through a raw pointer, which owns nothing: what holds the place it
// points at still finalizes it, so the value moved out would be finalized
// twice. Moving a value out of raw memory for good, leaving the place holding
// nothing, is 'mem.readRaw', whose fallback body '{*p}' is an '@intrinsic'
// one, let through. Returns 1 when it refused.
static int flowRefuseMoveThrough(INode *node, INode *ref) {
    if (iexpGetTypeDcl(ref)->tag == PtrTag) {
        if (flowCurrent && flowCurrent->intrinsic)
            return 0;
        errorMsgNode(node, ErrorMoveRawPtr, "May not move a value out through a raw pointer, which does not own it. Use 'mem.readRaw(p)', which leaves the place holding nothing.");
        return 1;
    }
    if (flowIsBorrowedRef(ref)) {
        errorMsgNode(node, ErrorMoveOut, "May not move a value out through a borrowed reference, which does not own it.");
        return 1;
    }
    if (flowIsSharedOwner(ref)) {
        errorMsgNode(node, ErrorMoveOut, "May not move a value out through a shared owning reference, which does not solely own it.");
        return 1;
    }
    return 0;
}

// Refuse a move out of an indexed element reached through a borrow: of a
// slice, of an array a borrow points at, or the place a type's '[]' lends
// ('let s = l[0]' of a 'List[String]', FlagIndexPlace). The collection still
// holds the element, as Rust's "cannot move out of index" says; the remedies
// are a borrow of it, a swap, or a method taking it out. Returns 1 when it refused.
static int flowRefuseMoveIndexed(INode *node, INode *ref) {
    if (!flowIsBorrowedRef(ref))
        return 0;
    errorMsgNode(node, ErrorMoveElem,
        "May not move a value out of an indexed element, which the collection still holds. Borrow it, '&x[i]'; swap a value in, '<->' or 'swap'; or take it out, 'remove'.");
    return 1;
}

// *********************
// Variable state along each path, for the main walk
//
// The flags on a declaration (VarInitialized, VarMoved, VarHollow) are the walk's
// state as it goes. An 'if' walks each arm from the state its conditions leave
// and joins them after (ifFlow): a flag any live arm set is set, so a value moved
// on some arm counts as moved -- it may not be used again -- while an arm that
// jumped away contributes nothing. A 'return' leaves the function; a 'break' or
// 'continue' goes to its loop, which gathers the state each one leaves and joins
// them, with its body's end, where the loop ends (flowLoopEnd). So every change
// goes through flowVarSetFlags, which logs the old flags while an 'if' or a loop
// is being walked and the variable was declared outside the innermost
// conditional part (a variable declared inside an arm leaves scope with it).
// Whether a variable holds its value at a scope's end on every path is the path
// walk's to say, when the flags could differ by path (flowDropNote); this state
// only says what may be used.
// *********************

uint16_t flowDepth = 0;
FlowState *flowCurrent = NULL;
static uint32_t flowForks = 0;     // how many 'if's and loops are being walked

typedef struct {
    VarDclNode *var;
    Nodes *hollowed;
    uint16_t flags;
} FlowVarEnt;

struct FlowVarPath {
    struct FlowVarPath *next;
    uint32_t cnt;
    FlowVarEnt ents[];
};

static FlowVarEnt *flowVarLog = NULL;
static uint32_t flowVarLogN = 0;
static uint32_t flowVarLogCap = 0;

// The loops being walked, innermost last: where each began in the log, and the
// state each 'break' and each 'continue' to it left
typedef struct {
    BlockNode *loop;
    struct FlowVarPath *breaks;     // only the jumps whose path wrote something
    struct FlowVarPath *conts;
    uint32_t mark;
    uint32_t nbreaks;               // every jump
    uint32_t nconts;
} FlowLoopFrame;

static FlowLoopFrame *flowLoops = NULL;
static uint32_t flowLoopN = 0;
static uint32_t flowLoopCap = 0;

static int flowNodesHas(Nodes *nodes, INode *node);
static void flowSeamHollow(FlowState *fstate, Nodes **hollowed);

void flowVarSetFlags(VarDclNode *var, uint16_t flags, Nodes *hollowed) {
    // Inside a loop a store that changes nothing is logged too: a loop's end
    // asks which variables each path to a 'break' wrote (flowLoopEnd)
    if (var->flowtempflags == flags && var->hollowed == hollowed && flowLoopN == 0)
        return;
    if (flowForks > 0 && var->flowdepth < flowDepth) {
        if (flowVarLogN == flowVarLogCap) {
            uint32_t oldcap = flowVarLogCap;
            flowVarLogCap = oldcap ? oldcap << 1 : 64;
            FlowVarEnt *grown = (FlowVarEnt *)memAllocBlk(flowVarLogCap * sizeof(FlowVarEnt));
            if (oldcap)
                memcpy(grown, flowVarLog, oldcap * sizeof(FlowVarEnt));
            flowVarLog = grown;
        }
        FlowVarEnt *ent = &flowVarLog[flowVarLogN++];
        ent->var = var;
        ent->flags = var->flowtempflags;
        ent->hollowed = var->hollowed;
    }
    var->flowtempflags = flags;
    var->hollowed = hollowed;
    // A seam reads the moves that hollowed each variable where it stands
    // (flowSeamHollow), so each variable ever hollowed is listed
    if ((flags & VarHollow) && flowCurrent != NULL && !flowNodesHas(flowCurrent->hollowvars, (INode *)var)) {
        if (flowCurrent->hollowvars == NULL)
            flowCurrent->hollowvars = newNodes(4);
        nodesAdd(&flowCurrent->hollowvars, (INode *)var);
    }
}

void flowFnBegin(FlowState *fstate) {
    flowDepth = 0;
    flowCurrent = fstate;
    flowVarLogN = 0;
    flowForks = 0;
    flowLoopN = 0;
}

uint32_t flowVarLogPos() {
    return flowVarLogN;
}

uint32_t flowVarLogMark() {
    ++flowForks;
    return flowVarLogN;
}

FlowVarPath *flowVarPathTake(uint32_t mark, FlowVarPath *next) {
    uint32_t cnt = flowVarLogN - mark;
    FlowVarPath *path = (FlowVarPath *)memAllocBlk(sizeof(FlowVarPath) + cnt * sizeof(FlowVarEnt));
    path->next = next;
    path->cnt = 0;
    for (uint32_t i = mark; i < flowVarLogN; ++i) {
        VarDclNode *var = flowVarLog[i].var;
        uint32_t k;
        for (k = 0; k < path->cnt && path->ents[k].var != var; ++k)
            ;
        if (k < path->cnt)
            continue;
        FlowVarEnt *ent = &path->ents[path->cnt++];
        ent->var = var;
        ent->flags = var->flowtempflags;
        ent->hollowed = var->hollowed;
    }
    return path;
}

void flowVarRollback(uint32_t mark) {
    while (flowVarLogN > mark) {
        FlowVarEnt *ent = &flowVarLog[--flowVarLogN];
        ent->var->flowtempflags = ent->flags;
        ent->var->hollowed = ent->hollowed;
    }
}

static Nodes *flowNodesUnion(Nodes *a, Nodes *b);

void flowVarJoin(FlowVarPath *paths, uint32_t npaths) {
    --flowForks;
    for (FlowVarPath *path = paths; path; path = path->next) {
        for (uint32_t i = 0; i < path->cnt; ++i) {
            VarDclNode *var = path->ents[i].var;
            // Only once per variable: the first path that changed it gathers every path's
            int seen = 0;
            for (FlowVarPath *before = paths; before != path && !seen; before = before->next) {
                for (uint32_t k = 0; k < before->cnt; ++k) {
                    if (before->ents[k].var == var) {
                        seen = 1;
                        break;
                    }
                }
            }
            if (seen)
                continue;
            uint16_t flags = 0;
            Nodes *hollowed = NULL;
            uint32_t changed = 0;
            for (FlowVarPath *other = paths; other; other = other->next) {
                for (uint32_t k = 0; k < other->cnt; ++k) {
                    if (other->ents[k].var == var) {
                        flags |= other->ents[k].flags;
                        hollowed = flowNodesUnion(hollowed, other->ents[k].hollowed);
                        ++changed;
                        break;
                    }
                }
            }
            // A path that did not change it has it as it was at the fork
            if (changed < npaths) {
                flags |= var->flowtempflags;
                hollowed = flowNodesUnion(hollowed, var->hollowed);
            }
            // Moved or hollowed on some path, and the list of what hollowed it
            // is only for a variable still hollow
            if (!(flags & VarHollow))
                hollowed = NULL;
            flowVarSetFlags(var, flags, hollowed);
        }
    }
}

void flowLoopBegin(BlockNode *loop) {
    if (flowLoopN == flowLoopCap) {
        uint32_t oldcap = flowLoopCap;
        flowLoopCap = oldcap ? oldcap << 1 : 16;
        FlowLoopFrame *grown = (FlowLoopFrame *)memAllocBlk(flowLoopCap * sizeof(FlowLoopFrame));
        if (oldcap)
            memcpy(grown, flowLoops, oldcap * sizeof(FlowLoopFrame));
        flowLoops = grown;
    }
    FlowLoopFrame *frame = &flowLoops[flowLoopN++];
    frame->loop = loop;
    frame->breaks = NULL;
    frame->conts = NULL;
    frame->mark = flowVarLogMark();
    frame->nbreaks = 0;
    frame->nconts = 0;
}

int flowLoopJump(BlockNode *target, int iscontinue) {
    uint32_t f = flowLoopN;
    while (f > 0 && flowLoops[f - 1].loop != target)
        --f;
    if (f == 0 || target == NULL)
        return 0;
    FlowLoopFrame *frame = &flowLoops[f - 1];
    if (iscontinue) {
        if (flowVarLogPos() > frame->mark)
            frame->conts = flowVarPathTake(frame->mark, frame->conts);
        ++frame->nconts;
    }
    else {
        if (flowVarLogPos() > frame->mark)
            frame->breaks = flowVarPathTake(frame->mark, frame->breaks);
        ++frame->nbreaks;
    }
    return 1;
}

// The walk is at the end of the loop's body, having walked it once. Only a
// 'break' leaves the loop, and each was walked in the first pass only: in a
// later one it starts from the head, whose state joins the loop's entry, each
// 'continue' and the body's end. So the state after the loop is, for each
// variable, the join over the breaks of what the path to each left it, or, where
// the path did not write it, of what it held at the head
void flowLoopEnd(int bodylive) {
    FlowLoopFrame *frame = &flowLoops[--flowLoopN];
    // No break: nothing reaches the code after the loop, and the state stands
    if (frame->nbreaks == 0) {
        --flowForks;
        return;
    }
    FlowVarPath *head = frame->conts;
    uint32_t nhead = frame->nconts + 1;
    if (bodylive) {
        if (flowVarLogPos() > frame->mark)
            head = flowVarPathTake(frame->mark, head);
        ++nhead;
    }
    flowVarRollback(frame->mark);
    ++flowForks;    // each join closes one
    flowVarJoin(head, nhead);
    flowVarJoin(frame->breaks, frame->nbreaks);
}

// The variable owning a variable's value: a match's binding stands for the
// matched value, whose variable owns it
VarDclNode *flowDropOwner(VarDclNode *var) {
    INode *matched;
    while ((matched = flowMatchBound((INode *)var)) != NULL) {
        INode *dcl = ((NameUseNode *)matched)->dclnode;
        if (dcl->tag != VarDclTag)
            break;
        var = (VarDclNode *)dcl;
    }
    return var;
}

int flowNoDeath(INode *type) {
    INode *dcl = flowGateNamed(type);
    switch (dcl->tag) {
    case IntNbrTag:
    case UintNbrTag:
    case FloatNbrTag:
    case VoidTag:
        return 1;
    default:
        return 0;
    }
}

// Asked once per variable, and remembered: at every store in a loop or a
// branch the question would otherwise walk the type again
//
// An init's 'self: &new' is never tracked: it is a reference that is reached only
// through itself (flowNewSelf) and never moved, passed, or dropped, whatever the
// use that hands it to a method or to 'selfactor' looks like to the move rules.
// Tracked, a use inside a branch or a loop would turn the drop walk on for it
// and refuse the next use, or the first, as moved.
int flowDropTracked(VarDclNode *var) {
    if (var->flowtracked == 0) {
        var->flowtracked = var->scope > 0 && !(var->flags & FlagStatic) && var->vtype
            && !flowNewSelfVar(var)
            && !flowNoDeath(var->vtype)
            && (itypeIsMove(var->vtype) || itypeNeedsFinal(var->vtype)) ? 2 : 1;
    }
    return var->flowtracked == 2;
}

// A local declared without a value is tracked whatever its type, so that the
// path walk can refuse a use some path reaching it did not give a value to: a
// number or a borrowed reference given one in one arm of an 'if' is as unsafe
// to read as an owner is. One declared with a value holds it on every path (a
// type with nothing to move or finalize is never moved out), so it stays
// untracked and costs the path walk nothing.
void flowDropTrackUninit(VarDclNode *var) {
    if (var->scope > 0 && !(var->flags & FlagStatic) && var->vtype)
        var->flowtracked = 2;
}

void flowDropNote(FlowState *fstate, VarDclNode *var) {
    if (fstate == NULL || fstate->dropgate)
        return;
    var = flowDropOwner(var);
    if (flowDepth > var->flowdepth && flowDropTracked(var))
        fstate->dropgate = 1;
}

VarDclNode *flowLvalRootVar(INode *lval) {
    INode *node = lval;
    while (1) {
        if (isNameUseNode(node) && isExpNode(node)) {
            if (node == lval)
                return NULL;
            INode *dcl = ((NameUseNode *)node)->dclnode;
            if (dcl->tag != VarDclTag || ((VarDclNode *)dcl)->scope == 0 || (dcl->flags & FlagStatic))
                return NULL;
            return (VarDclNode *)dcl;
        }
        switch (node->tag) {
        case FldAccessTag:
        {
            INode *objfn = ((FnCallNode *)node)->objfn;
            if (iexpGetTypeDcl(objfn)->tag != StructTag && iexpGetTypeDcl(objfn)->tag != TTupleTag)
                return NULL;
            node = objfn;
            break;
        }
        case ArrIndexTag:
        {
            INode *objfn = ((FnCallNode *)node)->objfn;
            if (iexpGetTypeDcl(objfn)->tag != ArrayTag)
                return NULL;
            node = objfn;
            break;
        }
        case CastTag:
            if (node->flags & FlagConvert)
                return NULL;
            node = ((CastNode *)node)->exp;
            break;
        default:
            return NULL;
        }
    }
}

// The use of the local whose own storage 'place' lies in, or NULL. The way to
// it goes through fields, elements of arrays held by value, and the borrows
// type check makes of them to borrow from it ('&a[i]' is '(&a)[i]', and each
// link of the chain after it, FlagBorrow, gives the next reference into the
// same storage). Any other reference on the way is not the variable's own
// storage: what happens to it meanwhile is the loan walk's (flowGateIndex,
// flowGateCompound)
static NameUseNode *flowPlaceLocal(INode *place) {
    while (1) {
        if (isNameUseNode(place) && isExpNode(place)) {
            INode *dcl = ((NameUseNode *)place)->dclnode;
            if (dcl->tag != VarDclTag || ((VarDclNode *)dcl)->scope == 0 || (dcl->flags & FlagStatic))
                return NULL;
            return (NameUseNode *)place;
        }
        switch (place->tag) {
        case FldAccessTag:
        case ArrIndexTag: {
            INode *from = ((FnCallNode *)place)->objfn;
            uint16_t type = iexpGetTypeDcl(from)->tag;
            int chain = from->tag == BorrowTag || from->tag == ArrayBorrowTag
                || ((from->tag == ArrIndexTag || from->tag == FldAccessTag) && (from->flags & FlagBorrow));
            if (!chain && (type == RefTag || type == ArrayRefTag || type == VirtRefTag || type == PtrTag))
                return NULL;
            place = from;
            break;
        }
        case BorrowTag:
        case ArrayBorrowTag:
            place = ((RefNode *)place)->vtexp;
            break;
        case CastTag:
            if (place->flags & FlagConvert)
                return NULL;
            place = ((CastNode *)place)->exp;
            break;
        default:
            return NULL;
        }
    }
}

// Walk the indexes of a place read or borrowed. Generation makes the address of
// what is indexed before it makes the index, and reaches the element after, so
// an index that moves the variable holding what is indexed uses it after the
// move, as 'let i = take(a); a[i]' does. (A store's index is walked before the
// store asks about its variable, assignlvalrtype)
void flowIndexArgs(FlowState *fstate, FnCallNode *index) {
    NameUseNode *use = flowPlaceLocal((INode *)index);
    VarDclNode *var = use ? (VarDclNode *)use->dclnode : NULL;
    // One already moved was refused as the place was walked
    int held = var && !(var->flowtempflags & (VarMoved | VarHollow));
    flowGateIndex(fstate, (INode *)index);
    INode **argsp;
    uint32_t cnt;
    for (nodesFor(index->args, cnt, argsp))
        flowLoadValue(fstate, argsp);
    if (held && (var->flowtempflags & (VarMoved | VarHollow)))
        errorMsgNode((INode *)use, ErrorMove,
            "This variable's value is moved out by the index, before the element is reached. It is no longer there to index.");
}

// The temporary a compound assignment's store writes through, or NULL
VarDclNode *flowCompoundTemp(INode *lval) {
    if (lval->tag != DerefTag)
        return NULL;
    INode *ref = ((StarNode *)lval)->vtexp;
    if (!isNameUseNode(ref))
        return NULL;
    VarDclNode *tmp = (VarDclNode *)((NameUseNode *)ref)->dclnode;
    if (tmp == NULL || tmp->tag != VarDclTag || tmp->namesym != tempName || tmp->value == NULL)
        return NULL;
    return tmp;
}

// A temporary given a reference some name holds writes through it, and one
// given a borrow writes into the place that borrow names
NameUseNode *flowCompoundLocal(VarDclNode *tmp) {
    if (tmp->value == NULL || (tmp->value->tag != BorrowTag && tmp->value->tag != ArrayBorrowTag))
        return NULL;
    return flowPlaceLocal(tmp->value);
}

// Walk the value of an assignment. A compound one, 'x += e' as
// '{let tmp = &mut x; *tmp = *tmp + e}' (fnCallOpAssgn), reaches its place
// before 'e' and writes into it after, so an 'e' that moves the variable the
// place lies in uses it after the move, as 'let v = e; x += v' does. A move
// that gives the variable a new value before the write is none.
void flowAssignValue(FlowState *fstate, INode *lval, INode **rvalp) {
    VarDclNode *tmp = flowCompoundTemp(lval);
    NameUseNode *use = tmp ? flowCompoundLocal(tmp) : NULL;
    VarDclNode *var = use ? (VarDclNode *)use->dclnode : NULL;
    // One already moved was refused as the place was borrowed
    int held = var && !(var->flowtempflags & (VarMoved | VarHollow));
    flowLoadValue(fstate, rvalp);
    if (held && (var->flowtempflags & (VarMoved | VarHollow)))
        errorMsgNode((INode *)use, ErrorMove,
            "This variable's value is moved out by the right side of the compound assignment, before the result is stored. It is no longer there to change.");
}

// A copy of 'nodes' with 'node' added, so that a list an undo log remembers is
// never changed under it
static Nodes *flowNodesWith(Nodes *nodes, INode *node) {
    Nodes *copy = newNodes(nodes ? nodes->used + 1 : 2);
    INode **nodesp;
    uint32_t cnt;
    if (nodes) {
        for (nodesFor(nodes, cnt, nodesp))
            nodesAdd(&copy, *nodesp);
    }
    nodesAdd(&copy, node);
    return copy;
}

static int flowNodesHas(Nodes *nodes, INode *node);

static Nodes *flowNodesUnion(Nodes *a, Nodes *b) {
    if (b == NULL || a == b)
        return a;
    if (a == NULL)
        return b;
    INode **nodesp;
    uint32_t cnt;
    Nodes *both = a;
    for (nodesFor(b, cnt, nodesp)) {
        if (!flowNodesHas(both, *nodesp))
            both = flowNodesWith(both, *nodesp);
    }
    return both;
}

// Add a variable to a list of the variables a move leaves without their value
static void flowAddMoved(Nodes **moved, INode *vardcl) {
    INode **nodesp;
    uint32_t cnt;
    if (*moved == NULL)
        *moved = newNodes(4);
    for (nodesFor(*moved, cnt, nodesp)) {
        if (*nodesp == vardcl)
            return;
    }
    nodesAdd(moved, vardcl);
}

// What one move does to the variables it reads, beside the list of variables it
// leaves without their value: the ones whose whole value moved, and the moves
// that took what a local owning reference points at, or an element of it. Neither is
// narrowed to what every value of a block or an 'if' moves (flowMoveExit).
typedef struct {
    Nodes *wholes;    // variables whose own value moved
    Nodes *hollow;    // move sources, each reaching a local owning reference
    int nomark;       // walking a match binding's matched value: the binding's use is the move site
    Nodes *hollowuse; // for each in 'hollow', the use of the owner's name it is reached through
} MoveParts;

// The local variable holding an owning reference that 'ref' names, or NULL.
// Moving a value out through such a reference -- which flowRefuseMoveThrough
// has let through only for a sole owner -- empties the allocation, not the
// variable: the variable still owns the allocation, whose memory must go back.
VarDclNode *flowOwningLocal(INode *ref) {
    if (!(isNameUseNode(ref) && isExpNode(ref)))
        return NULL;
    VarDclNode *var = (VarDclNode *)((NameUseNode *)ref)->dclnode;
    if (var->tag != VarDclTag || var->scope == 0)
        return NULL;
    RefNode *reftype = (RefNode *)itypeGetTypeDcl(var->vtype);
    if (reftype->tag != RefTag || !regionIsOwning(reftype->region))
        return NULL;
    return var;
}

static void flowMoveSource(INode *node, Nodes **moved, INode *top, MoveParts *parts);

// Does this expression give what a store left in its target: an ordinary
// assignment, or the block a compound assignment was rewritten as? ':=' gives
// the value it replaced, which the target no longer holds.
int flowGivesStored(INode *node) {
    if (node->tag == AssignTag)
        return ((AssignNode *)node)->assignType == NormalAssign;
    return node->tag == BlockTag && (node->flags & FlagOpAssgnBlk);
}

// Is this field access the payload of a match's binding of a variant that has
// that one field and nothing else, where what the match took apart is held in a
// variable of the match's own (the one `match f()` makes for a temporary, or a
// loop over a cursor)? Nothing else names that variable, and the variant has no
// finalizer of its own, so the payload moving out leaves nothing behind to
// finalize or to read: the move is the matched value's, whole (flowMatchBound).
static int flowTakesSoleField(FnCallNode *fld) {
    INode *obj = fld->objfn;
    if (!(isNameUseNode(obj) && isExpNode(obj)) || !isNameUseNode(fld->methfld))
        return 0;
    INode *bound = ((NameUseNode *)obj)->dclnode;
    INode *matched = flowMatchBound(bound);
    if (matched == NULL)
        return 0;
    INode *holder = ((NameUseNode *)matched)->dclnode;
    if (holder->tag != VarDclTag || !nameIsMatchHolder(((VarDclNode *)holder)->namesym))
        return 0;
    INode *variant = itypeGetTypeDcl(((VarDclNode *)bound)->vtype);
    if (variant->tag != StructTag)
        return 0;
    StructNode *vstruct = (StructNode *)variant;
    StructNode *enumdcl = structBaseTraitDcl(vstruct);
    if (enumdcl == NULL || !(enumdcl->flags & EnumType))
        return 0;
    if (iNsTypeFindFnField((INsTypeNode *)variant, finalName) != NULL)
        return 0;
    // (An enum's own fields, its tag, lead the variant's: one more is the payload)
    return vstruct->fields.used == enumdcl->fields.used + 1;
}

// Refuse a move out of a field, 'fld' being the field access on the chain
// walked inwards from 'top', the value moving. Whether the value is the
// field's own or one reached through it -- an element of an array field, what
// an owning reference field points at -- the struct or tuple holding the field
// would be left with a hole in it, which it could neither be used with nor
// finalized with. So nothing moves out of a field: '<->' swaps a value in and
// out of it, and moving the whole struct takes every field with it.
static void flowRefuseMoveField(FnCallNode *fld, INode *top) {
    INode *methfld = fld->methfld;
    INode *whole = top;
    while (whole->tag == CastTag)
        whole = ((CastNode *)whole)->exp;
    if (methfld->tag == ULitTag) {
        errorMsgNode(top, ErrorMoveField,
            (INode *)fld == whole ? "May not move element %d out of the tuple that holds it. Swap a value in with '<->', or move the whole tuple."
                : "May not move a value out through element %d of a tuple, which would be left with a hole in it. Swap a value in with '<->', or move the whole tuple.",
            (int)((ULitNode *)methfld)->uintlit);
        return;
    }
    char *name = isNameUseNode(methfld) ? &((NameUseNode *)methfld)->namesym->namestr : "?";
    // A generator's parameters are fields of the value it is, which its body
    // reaches by their names: it may borrow or copy one, not move it out
    if (yieldAny() && (INode *)fld == whole && yieldGenOfStruct(iexpGetDerefTypeDcl(fld->objfn))) {
        errorMsgNode(top, ErrorMoveField,
            "May not move '%s' out of the generator that holds it: a generator keeps its parameters in the value it is, so its body may borrow or copy one, or swap a value in with '<->', but not move it out.",
            name);
        return;
    }
    errorMsgNode(top, ErrorMoveField,
        (INode *)fld == whole ? "May not move field '%s' out of the struct that holds it. Swap a value in with '<->', or move the whole struct."
            : "May not move a value out through field '%s', which would leave a hole in the struct that holds it. Swap a value in with '<->', or move the whole struct.",
        name);
}

// A move out through a local sole owner: the variable is in 'moved', so that a
// block's or an 'if''s values still narrow it as any moved variable, and the
// move itself is noted, to become the variable's hollow release.
static void flowMoveHollow(VarDclNode *owner, INode *owneruse, Nodes **moved, INode *top, MoveParts *parts) {
    if (moved == NULL)
        return;
    // Where it happens, for a drop flag
    owneruse->flags |= FlagHollowOut;
    flowAddMoved(moved, (INode *)owner);
    if (parts->hollow == NULL) {
        parts->hollow = newNodes(2);
        parts->hollowuse = newNodes(2);
    }
    nodesAdd(&parts->hollow, top);
    nodesAdd(&parts->hollowuse, owneruse);
}

static int flowIsOwnerRef(INode *node) {
    INode *type = iexpGetTypeDcl(node);
    return (type->tag == RefTag || type->tag == ArrayRefTag || type->tag == VirtRefTag)
        && regionIsOwning(((RefNode *)type)->region);
}

// Does a recast, a block or an 'if' hand on a value that moves though the node
// itself may be typed as one that copies? An owning reference that moves
// ('Rc[uni, T]', 'Uni[T]') recast as another owning type, and in a block or an
// 'if' any such owner, or a value recast to a type that moves (an enum's
// variant as its enum, where the arm keeps the variant's type).
static int flowHandsMoved(INode *node) {
    if (!isExpNode(node))
        return 0;
    INode **nodesp;
    uint32_t cnt;
    if (node->tag == IfTag) {
        for (nodesFor(((IfNode *)node)->condblk, cnt, nodesp)) {
            nodesp++; cnt--;
            if (flowHandsMoved(*nodesp))
                return 1;
        }
        return 0;
    }
    if (node->tag == BlockTag) {
        BlockNode *blk = (BlockNode *)node;
        INode *last = blk->stmts->used > 0 ? nodesLast(blk->stmts) : NULL;
        if (last != NULL && last->tag == BlockRetTag && !(blk->flags & FlagLoop)
            && flowHandsMoved(((BreakRetNode *)last)->exp))
            return 1;
        if (blk->breaks) {
            for (nodesFor(blk->breaks, cnt, nodesp)) {
                if ((*nodesp)->tag == BreakTag && flowHandsMoved(((BreakRetNode *)*nodesp)->exp))
                    return 1;
            }
        }
        return 0;
    }
    if (node->tag == CastTag && flowCastCarries(node)) {
        if (iexpIsMove(node))
            return 1;
        return flowIsOwnerRef(node) && flowHandsMoved(((CastNode *)node)->exp);
    }
    // A '&uni' held where others reach it is not reborrowed (borrowUniReborrows),
    // so an arm that gives it as it is takes it out, though the block or 'if' may
    // be typed as the '&imm' that was wanted
    return (flowIsOwnerRef(node) || borrowUniSharedPlace(node, (INode*)uniPerm)) && iexpIsMove(node);
}

// Does taking this value move something? Its own type says so, or what it hands
// on does. Where an owner's permission changes ('Rc[uni, T]' wanted as
// 'Rc[mut, T]'), the owner moves whether the type step builds nothing (an 'if'
// arm's value keeps its 'uni' type) or a recast, as to an enrichment or trait
// of the value type, typed as the counted reference it was wanted as.
int flowValueMoves(INode *node) {
    if (!isExpNode(node))
        return 0;
    if (iexpIsMove(node))
        return 1;
    return (node->tag == IfTag || node->tag == BlockTag || node->tag == CastTag) && flowHandsMoved(node);
}

// Walk one of the values a block or an 'if' may hand back, narrowing 'common'
// to the variables that every value walked so far moves out of ('first' says
// none has been walked yet). With 'moved' NULL the walk only checks.
static void flowMoveExit(INode *exp, Nodes **moved, Nodes **common, int *first, MoveParts *parts) {
    Nodes *these = NULL;
    if (flowValueMoves(exp))
        flowMoveSource(exp, moved ? &these : NULL, exp, parts);
    if (moved == NULL)
        return;
    if (*first) {
        *first = 0;
        *common = these;
        return;
    }
    Nodes *kept = NULL;
    if (*common != NULL && these != NULL) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(*common, cnt, nodesp)) {
            INode **thesep;
            uint32_t thesecnt;
            for (nodesFor(these, thesecnt, thesep)) {
                if (*thesep == *nodesp)
                    flowAddMoved(&kept, *nodesp);
            }
        }
    }
    *common = kept;
}

// A move out through a temporary sole owner, '*make()': the temporary still
// owns the allocation, whose memory goes back at the end of its statement
// without what moved, as a hollowed variable's does (genlTempRelease)
static void flowTempHollow(TempNode *temp, Nodes **moved, INode *top) {
    if (moved == NULL)
        return;
    if (temp->moved == NULL)
        temp->moved = newNodes(2);
    if (!flowNodesHas(temp->moved, top))
        nodesAdd(&temp->moved, top);
}

// Walk inwards from a moved value to its source: refuse a move out of a place
// that does not own the value, and, when 'moved' is given, add to it each
// source variable the move leaves without its value. A value reached through a
// borrowed reference still belongs to what was borrowed, and one reached through
// a shared owning reference still belongs to its other holders, so moving it out
// would leave two owners of one value. A chain that passes through a field is
// refused whatever it reaches (flowRefuseMoveField).
//
// 'top' is the outermost node of the chain of elements, dereferences and
// recasts being walked -- the expression that names the value moving. A chain
// that reaches a local owning reference through a dereference moves the
// referent out and leaves the variable owning the allocation (an element of the
// array it points at is refused: ErrorMoveElem): 'parts' notes the move as hollowing the
// variable rather than as moving it.
static void flowMoveSource(INode *node, Nodes **moved, INode *top, MoveParts *parts) {
    // What an assignment gives is what it stored, which its target holds and
    // will finalize: taking it, or what is reached through it, makes a second
    // owner (doc/manual/rec-moves.html#swap)
    if (flowGivesStored(node)) {
        errorMsgNode(top, ErrorMove,
            "May not take the value of an assignment when its type moves: the value stays where it was stored, which owns it. Assign first and then use the place, or use ':=' for the value it replaced.");
        return;
    }
    // For a variable, its value is what moves. A variable a match binds is the
    // matched value under its variant's name, which owns it (flowMatchBound):
    // moving the one moves the other.
    if (isNameUseNode(node) && isExpNode(node)) {
        VarDclNode *vardclnode = (VarDclNode *)((NameUseNode*)node)->dclnode;
        if (moved) {
            flowAddMoved(moved, (INode *)vardclnode);
            flowAddMoved(&parts->wholes, (INode *)vardclnode);
            // Where the value leaves, for a drop flag. A match's binding is
            // marked, not the matched value's name its declaration reads: the
            // move happens here, and the flag is the matched value's variable's
            // (flowDropOwner).
            // The match's own variable ('_') is named by one name use every
            // pattern and binding shares, so no one site can be marked on it.
            if (!parts->nomark && !nameIsMatchHolder(vardclnode->namesym))
                node->flags |= FlagMoveOut;
        }
        if (vardclnode->scope == 0) {
            errorMsgNode(node, ErrorInvType, "May not move a value out of a global variable.");
        }
        INode *matched = flowMatchBound((INode *)vardclnode);
        if (matched) {
            int nomark = parts ? parts->nomark : 0;
            if (parts)
                parts->nomark = 1;
            flowMoveSource(matched, moved, top, parts);
            if (parts)
                parts->nomark = nomark;
        }
        return;
    }
    switch (node->tag) {
    case FldAccessTag:
        // The one field of a variant a match took apart, out of a matched value
        // nobody can name again: the field is the whole value, so it moves with
        // the matched value, which is then not finalized
        if (flowTakesSoleField((FnCallNode *)node)) {
            flowMoveSource(((FnCallNode *)node)->objfn, moved, top, parts);
            return;
        }
        flowRefuseMoveField((FnCallNode *)node, top);
        return;

    // Go inwards to find the variable to mark it as moved. An element read
    // straight through a reference -- a slice, which takes no injected
    // dereference -- is read through that reference.
    case ArrIndexTag:
    {
        // A borrow of an element or of a range, '&uni a[i]' or '&uni s[a..<b]',
        // is the new reference it makes, as a borrow of a field is (the
        // default arm): nothing is moved out of the place it borrows from
        if (((FnCallNode*)node)->flags & FlagBorrow)
            break;
        INode *objfn = ((FnCallNode*)node)->objfn;
        if (flowRefuseMoveIndexed(node, objfn) || flowRefuseMoveThrough(node, objfn))
            return;
        // An element of the array a local or temporary sole owner points at,
        // 'a[0]' or '(*a)[0]': moving it out would leave that array with a hole
        // in it as well, and hollowing the owner would free the elements that
        // stayed without finalizing them. Only the whole array moves out.
        {
            INode *soleref = objfn->tag == DerefTag ? ((StarNode *)objfn)->vtexp : objfn;
            if (soleref != objfn
                && (flowRefuseMoveIndexed(node, soleref) || flowRefuseMoveThrough(node, soleref)))
                return;
            INode *reftype = iexpGetTypeDcl(soleref);
            if (reftype->tag == RefTag
                && (flowOwningLocal(soleref) || soleref->tag == TempTag)
                && itypeGetTypeDcl(((RefNode *)reftype)->vtexp)->tag == ArrayTag) {
                errorMsgNode(top, ErrorMoveElem,
                    "May not move a value out of an element of an array, which would be left with a hole in it. Swap a value in with '<->', or move the whole array.");
                return;
            }
        }
        VarDclNode *owner = flowOwningLocal(objfn);
        if (owner) {
            flowMoveHollow(owner, objfn, moved, top, parts);
            return;
        }
        if (objfn->tag == TempTag && iexpGetTypeDcl(objfn)->tag == RefTag) {
            flowTempHollow((TempNode *)objfn, moved, top);
            return;
        }
        // An element of an array held by value: moving it out would leave the
        // array with a hole in it, which it could neither be used with nor
        // finalized with. (An array reached through a field, another element
        // or a dereference is refused by that arm; a global, above.)
        if (iexpGetTypeDcl(objfn)->tag == ArrayTag
            && objfn->tag != FldAccessTag && objfn->tag != ArrIndexTag
            && objfn->tag != DerefTag && objfn->tag != CastTag
            && !(isNameUseNode(objfn) && isExpNode(objfn)
                && ((VarDclNode *)((NameUseNode *)objfn)->dclnode)->scope == 0)) {
            errorMsgNode(top, ErrorMoveElem,
                "May not move a value out of an element of an array, which would be left with a hole in it. Swap a value in with '<->', or move the whole array.");
            return;
        }
        flowMoveSource(objfn, moved, top, parts);
        break;
    }
    case DerefTag:
    {
        INode *ref = ((StarNode*)node)->vtexp;
        if ((node->flags & FlagIndexPlace) && flowRefuseMoveIndexed(node, ref))
            return;
        if (flowRefuseMoveThrough(node, ref))
            return;
        VarDclNode *owner = flowOwningLocal(ref);
        if (owner) {
            flowMoveHollow(owner, ref, moved, top, parts);
            return;
        }
        if (ref->tag == TempTag) {
            flowTempHollow((TempNode *)ref, moved, top);
            return;
        }
        flowMoveSource(ref, moved, top, parts);
        break;
    }

    // A value moved out of a temporary by value -- an element of the array
    // it is -- leaves it with a hole: like a local array an element moved out
    // of, it is not finalized, and what else it held leaks
    case TempTag:
        if (moved)
            ((TempNode *)node)->kept = 1;
        break;

    // A recast is its operand under another type name -- an enrichment and its
    // base, which share one representation -- so moving it moves the operand,
    // and so does a conversion that carries its owner (flowCastCarries). Not a
    // number or a raw pointer cast to a reference ('usize as *T as &uni T'): the
    // operand is a plain value that is copied, and the one-holder claim begins at
    // the cast, which whoever writes it vouches for. The walk stops there, so the
    // number or pointer stays where it was (a global's refusal, a local's 'moved').
    case CastTag:
        if (flowCastCarries(node)) {
            INode *operand = ((CastNode*)node)->exp;
            INode *opdcl = iexpGetTypeDcl(operand);
            if (opdcl->tag == PtrTag || opdcl->tag == IntNbrTag || opdcl->tag == UintNbrTag)
                break;
            flowMoveSource(operand, moved, top, parts);
        }
        break;

    // A tuple literal has no storage of its own: its sources are its elements,
    // and only a move-typed element is moved out of, the rest are copied
    case VTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode*)node)->elems, cnt, nodesp)) {
            if (flowValueMoves(*nodesp))
                flowMoveSource(*nodesp, moved, *nodesp, parts);
        }
        break;
    }

    // A block's value is what it hands back: its final expression and the value
    // of each break that leaves it. A 'return' leaves the function, not the block,
    // and blockFlow checks it there. A loop's final expression is not one of
    // them: it loops back. Where each value came from is checked, and a variable
    // is moved out of only when every value the block can hand back moves it.
    // One moved on only some of them is a conditional move, which is left as it
    // was: moved-ness is kept per function, not per path, so marking it would
    // leak it on the paths that leave it in place.
    case BlockTag:
    {
        BlockNode *blk = (BlockNode *)node;
        Nodes *common = NULL;
        int first = 1;
        INode **nodesp;
        uint32_t cnt;
        INode *last = blk->stmts->used > 0 ? nodesLast(blk->stmts) : NULL;
        if (last != NULL && last->tag == BlockRetTag) {
            // A loop's final expression loops back, so nothing takes what an
            // assignment there gives
            if (blk->flags & FlagLoop) {
                if (!flowGivesStored(((BreakRetNode *)last)->exp))
                    flowResultMove(((BreakRetNode *)last)->exp);
            }
            else
                flowMoveExit(((BreakRetNode *)last)->exp, moved, &common, &first, parts);
        }
        if (blk->breaks) {
            for (nodesFor(blk->breaks, cnt, nodesp)) {
                if ((*nodesp)->tag == BreakTag)
                    flowMoveExit(((BreakRetNode *)*nodesp)->exp, moved, &common, &first, parts);
            }
        }
        if (moved && common) {
            for (nodesFor(common, cnt, nodesp))
                flowAddMoved(moved, *nodesp);
        }
        break;
    }
    // An 'if' is the value of whichever branch block runs, so it moves out of
    // what every branch moves out of, as a block does
    case IfTag:
    {
        Nodes *common = NULL;
        int first = 1;
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((IfNode *)node)->condblk, cnt, nodesp)) {
            nodesp++; cnt--;
            flowMoveExit(*nodesp, moved, &common, &first, parts);
        }
        if (moved && common) {
            for (nodesFor(common, cnt, nodesp))
                flowAddMoved(moved, *nodesp);
        }
        break;
    }

    // For any other node, no source variable to mark as moved
    default:
        break;
    }
}

static int flowNodesHas(Nodes *nodes, INode *node) {
    INode **nodesp;
    uint32_t cnt;
    if (nodes == NULL)
        return 0;
    for (nodesFor(nodes, cnt, nodesp)) {
        if (*nodesp == node)
            return 1;
    }
    return 0;
}

// The local owning reference a hollowing move's chain reaches, walked inwards
// exactly as flowMoveSource walked it
static VarDclNode *flowHollowOwner(INode *exp) {
    while (1) {
        INode *inner;
        switch (exp->tag) {
        case ArrIndexTag:
            inner = ((FnCallNode *)exp)->objfn; break;
        case DerefTag:
            inner = ((StarNode *)exp)->vtexp; break;
        case CastTag:
            exp = ((CastNode *)exp)->exp;
            continue;
        default:
            return NULL;
        }
        VarDclNode *owner = flowOwningLocal(inner);
        if (owner)
            return owner;
        exp = inner;
    }
}

// Deactivate source of a moved value (or say move is illegal)
//
// A move out through a local sole owner hollows the variable instead: it may
// not be used again, as if moved, but it still owns the allocation, which its
// release gives back without finalizing what moved (HollowNode). A variable
// whose whole value also moved is left to that move.
//
// A variable moved or hollowed by only some of the values a block or an 'if'
// hands back is moved or hollowed as far as its use goes: it may not be used
// again, since on some path it holds nothing. Whether it is released at its
// scope's end is a drop flag's to say, set where each value moves (the name
// use flowMoveSource marked), so the function's drops go to the path walk.
void flowHandleMove(INode *node) {
    Nodes *moved = NULL;
    MoveParts parts = { NULL, NULL, 0, NULL };
    INode **nodesp;
    uint32_t cnt;
    flowMoveSource(node, &moved, node, &parts);
    if (parts.wholes) {
        for (nodesFor(parts.wholes, cnt, nodesp)) {
            VarDclNode *var = (VarDclNode *)*nodesp;
            flowVarSetFlags(var, var->flowtempflags | VarMoved, var->hollowed);
            flowDropNote(flowCurrent, var);
            if (!flowNodesHas(moved, *nodesp) && flowCurrent && flowDropTracked(flowDropOwner(var)))
                flowCurrent->dropgate = 1;
        }
    }
    if (parts.hollow) {
        uint32_t at = 0;
        for (nodesFor(parts.hollow, cnt, nodesp)) {
            INode *owneruse = nodesGet(parts.hollowuse, at++);
            VarDclNode *owner = flowHollowOwner(*nodesp);
            if (flowNodesHas(parts.wholes, (INode *)owner))
                continue;
            flowVarSetFlags(owner, owner->flowtempflags | VarHollow, flowNodesWith(owner->hollowed, *nodesp));
            // Beside each move, the use of the owner's name it happens at: the
            // path walk meets that node, and says which moves reach a release
            if (!flowNodesHas(owner->hollowall, *nodesp)) {
                owner->hollowall = flowNodesWith(owner->hollowall, *nodesp);
                owner->hollowuse = flowNodesWith(owner->hollowuse, owneruse);
            }
            flowDropNote(flowCurrent, owner);
            if (!flowNodesHas(moved, (INode *)owner) && flowCurrent)
                flowCurrent->dropgate = 1;
        }
    }
}

// Refuse a move-typed value a scope hands back -- a return's or a block's
// result -- when its source does not own it. The source is not deactivated
// here: a local handed back is exempted from the scope's release by
// flowScopeDealias instead.
void flowResultMove(INode *node) {
    if (flowValueMoves(node))
        flowMoveSource(node, NULL, node, NULL);
}

// Is this type a counted reference: one into a region whose 'aliasRef' is called
// for each copy that becomes another owner? A virtual one ('Rc[Trait]') is
// counted exactly as a single reference is.
int flowIsRcRef(INode *type) {
    RefNode *reftype = (RefNode *)itypeGetTypeDcl(type);
    return (reftype->tag == RefTag || reftype->tag == VirtRefTag)
        && regionIsCounted(reftype->region);
}

// Is this type an owning reference into a region, single or virtual, or a
// tuple carrying one: what a store releases before it overwrites (genlStore)?
// What a scope's end does to a variable is itypeNeedsFinal's wider question.
int flowIsOwningType(INode *type) {
    INode *typedcl = itypeGetTypeDcl(type);
    if (typedcl->tag == RefTag || typedcl->tag == VirtRefTag) {
        RefNode *reftype = (RefNode *)typedcl;
        return regionIsOwning(reftype->region);
    }
    if (typedcl->tag == TTupleTag) {
        INode **elemp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)typedcl)->elems, cnt, elemp)) {
            if (flowIsOwningType(*elemp))
                return 1;
        }
    }
    return 0;
}

// Does a copy of a value of this type add a holder to a counted reference
// inside it, which the value's death releases? A struct's drop releases what
// its fields own, an enum's what its variant's fields own (genlStructDrop,
// genlEnumDrop), and a tuple's or an array's death each element's
// (genlFinalizeAt), so any of them holding a counted reference, directly or
// deeper, does; the count must then rise with each copy, or each copy's death
// would release the one holder again. A counted reference itself is
// flowIsRcRef's. A move type is never copied, so the answer is only ever asked
// of a copy type.
int flowHeldCounted(INode *type) {
    INode *typedcl = itypeGetTypeDcl(type);
    INode **nodesp;
    uint32_t cnt;
    switch (typedcl->tag) {
    case TTupleTag:
        for (nodesFor(((TupleNode *)typedcl)->elems, cnt, nodesp)) {
            if (flowIsRcRef(*nodesp) || flowHeldCounted(*nodesp))
                return 1;
        }
        return 0;
    case ArrayTag:
    {
        INode *elemtype = arrayElemType(typedcl);
        return flowIsRcRef(elemtype) || flowHeldCounted(elemtype);
    }
    case StructTag:
        break;
    default:
        return 0;
    }
    StructNode *strnode = (StructNode *)typedcl;
    if (strnode->flags & EnumType) {
        if (strnode->dropfn == NULL || strnode->derived == NULL)
            return 0;
        for (nodesFor(strnode->derived, cnt, nodesp)) {
            if (flowVariantHeldCounted(*nodesp))
                return 1;
        }
        return 0;
    }
    if (strnode->flags & TraitType)
        return 0;
    return flowVariantHeldCounted((INode *)strnode);
}

// Does a struct -- a variant among them -- hold a counted reference its drop
// releases: in a field of its own, or inside one (flowHeldCounted)?
//
// A struct holding itself by value, which Error 1069 reported, has no end to this
// walk: one already being walked answers 0, and the compile goes on to end with
// that error. The structs being walked are kept however deep they are held: an
// answer of 0 given for want of room would leave a copy uncounted that its death
// releases
int flowVariantHeldCounted(INode *variant) {
    static INode **walking = NULL;
    static uint32_t depth = 0;
    static uint32_t room = 0;
    for (uint32_t i = 0; i < depth; ++i) {
        if (walking[i] == variant)
            return 0;
    }
    if (depth == room) {
        room = room ? room * 2 : 64;
        walking = (INode **)realloc(walking, room * sizeof(INode *));
        if (walking == NULL)
            errorExit(ExitMem, "Error: Out of memory");
    }
    walking[depth++] = variant;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&((StructNode *)variant)->fields, cnt, nodesp)) {
        INode *fldtype = ((FieldDclNode *)*nodesp)->vtype;
        if (flowIsRcRef(fldtype) || flowHeldCounted(fldtype)) {
            --depth;
            return 1;
        }
    }
    --depth;
    return 0;
}

// If needed, inject a reference-count node for Rc/own references, adjusting the count by amt.
// A struct or an enum is one holder of each counted reference its drop releases
// (flowHeldCounted).
void flowInjectRefCountAmt(INode **nodep, int16_t amt) {
    INode *vtype = ((IExpNode*)*nodep)->vtype;
    INode *typedcl = itypeGetTypeDcl(vtype);
    int16_t *counts = NULL;
    if (typedcl->tag == TTupleTag) {
        // A tuple value is one holder of each counted reference it carries, so
        // every Rc element, and every element holding one, gets the
        // adjustment and every other element none.
        Nodes *elems = ((TupleNode *)typedcl)->elems;
        counts = (int16_t *)memAllocBlk(elems->used * sizeof(int16_t));
        int16_t *countp = counts;
        int anycounted = 0;
        INode **elemp;
        uint32_t cnt;
        for (nodesFor(elems, cnt, elemp)) {
            *countp = flowIsRcRef(*elemp) || flowHeldCounted(*elemp) ? amt : 0;
            anycounted |= *countp++;
        }
        if (!anycounted)
            return;
        amt = (int16_t)elems->used;
    }
    // No need for injected node if we are not dealing with Rc references
    else if (!flowIsRcRef(vtype) && !flowHeldCounted(vtype))
        return;

    // Inject the reference-count node
    RefCountNode *rcnode;
    newNode(rcnode, RefCountNode, RefCountTag);
    rcnode->exp = *nodep;
    rcnode->vtype = vtype;
    rcnode->amt = amt;
    rcnode->counts = counts;
    *nodep = (INode*)rcnode;
}

// If needed, inject a reference-count node for Rc/own references, adding one holder
void flowInjectRefCount(INode **nodep) {
    flowInjectRefCountAmt(nodep, 1);
}

// Does this cast hand on what its operand holds? A recast is its operand under
// another type name. A conversion makes a new value, except one into an owning
// virtual reference ('Uni[App]' from a 'Uni[Spinner]', or from a virtual 'Uni' of
// a trait it extends): that adds a vtable to the operand's one owner and keeps
// it, so the operand is moved out of, or counted, as a recast's would be.
int flowCastCarries(INode *cast) {
    if (!(cast->flags & FlagConvert))
        return 1;
    RefNode *totype = (RefNode *)iexpGetTypeDcl(cast);
    return totype->tag == VirtRefTag && regionIsOwning(totype->region);
}

// Handle when we know we are either copying or moving a value
// (e.g., for assignment or function arguments).
// Does this expression still hold its value after it is read?
// An lvalue names storage that keeps it; anything else is a temporary.
int flowIsLvalRead(INode *node) {
    if (isNameUseNode(node) && isExpNode(node))
        return 1;
    switch (node->tag) {
    case DerefTag:
    case ArrIndexTag:
    case FldAccessTag:
        return 1;
    // A recast reads its operand, and holds only what the operand holds
    case CastTag:
        return flowCastCarries(node) && flowIsLvalRead(((CastNode*)node)->exp);
    default:
        return 0;
    }
}

// Does a place still hold this expression's value once it is read: an lvalue
// (flowIsLvalRead), or an assignment, whose target keeps the value it stored
// ('a = b = make()' leaves the value in 'b' as well as in 'a')? The '_'
// placeholder keeps nothing.
int flowIsKeptRead(INode *node) {
    if (node->tag == AssignTag) {
        return !assignIsAnon(((AssignNode *)node)->lval);
    }
    return flowIsLvalRead(node);
}

// The payload a match's binding reads out of the matched value, where that is
// the match's own hidden variable and the variant has no other field
// (flowTakesSoleField), and the payload has a death of its own -- a counted
// reference, or a value holding one -- though it is not a move type. Nothing
// names the hidden variable but the pattern, and the pattern reads the payload
// once, so this read is the last of it: the payload moves out with the matched
// value instead of gaining a holder that the matched value's own release then
// undoes. (A read of a plain number copies, as it did.)
static int flowIsSolePayloadTake(INode *node) {
    return node->tag == FldAccessTag && isExpNode(node) && itypeNeedsFinal(((IExpNode *)node)->vtype)
        && flowTakesSoleField((FnCallNode *)node);
}

void flowHandleMoveOrCopy(INode **nodep) {
    // A tuple literal has no storage of its own: each element's value is moved
    // or copied into it on its own, as a struct literal's fields are, so a
    // counted reference read out of a variable gains a holder there
    if ((*nodep)->tag == VTupleTag) {
        INode **elemp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)*nodep)->elems, cnt, elemp))
            flowHandleMoveOrCopy(elemp);
        return;
    }
    if (flowValueMoves(*nodep) || flowIsSolePayloadTake(*nodep)) {
        // Moving needs to deactivate source variable use
        flowHandleMove(*nodep);
    }
    else {
        // A reference count is how many holders exist. Only a place that
        // still holds its reference afterwards adds a holder. A temporary --
        // an allocation, a call's result, a literal, a block's or an 'if''s
        // value -- hands over the reference it was born holding, and counting
        // that again would count one holder twice.
        if (flowIsKeptRead(*nodep))
            flowInjectRefCount(nodep);
    }
}

// Is this expression a candidate to be a variable's last use: a name use of a
// whole local or parameter that is not a move type, holds counted references
// and has something to do as it dies? Only the path walk can tell whether it
// is the last use on every path (flowpath.c, pwCandidate); a match's variable
// and its bindings, a global and a static are never candidates.
static int flowIsCandidate(INode *node) {
    if (!isNameUseNode(node) || !isExpNode(node))
        return 0;
    INode *dcl = ((NameUseNode *)node)->dclnode;
    if (dcl == NULL || dcl->tag != VarDclTag)
        return 0;
    VarDclNode *var = (VarDclNode *)dcl;
    if (var->scope == 0 || (var->flags & FlagStatic) || var->vtype == NULL)
        return 0;
    if (flowMatchBound(dcl) || nameIsMatchHolder(var->namesym))
        return 0;
    if (itypeGetTypeDcl(var->vtype)->tag == TTupleTag)
        return 0;
    return flowDropTracked(var) && itypeNeedsFinal(var->vtype);
}

void flowHandleMoveOrCopyLast(INode **nodep) {
    INode *node = *nodep;
    int cand = flowCurrent && !iexpIsMove(node) && flowIsCandidate(node);
    flowHandleMoveOrCopy(nodep);
    if (cand && (*nodep)->tag == RefCountTag && ((RefCountNode *)*nodep)->exp == node
        && ((RefCountNode *)*nodep)->counts == NULL) {
        ((RefCountNode *)*nodep)->cand = RefCandOpen;
        flowCurrent->dropgate = 1;
    }
}

// *********************
// Temporaries
//
// A value an expression makes and nothing takes -- a call's result whose field
// is read, a sole owner read through, an owner lent to a call as a borrow, a
// value thrown away -- dies at the end of the statement that made it, newest
// first, as a scope's locals do at its end (doc/manual/rec-methods.html#initfinal).
// Flow finds each where it is read or thrown away and wraps it in a TempNode;
// generation keeps it and finalizes it there. A temporary in an 'if' or
// 'while' condition dies at the condition's end, and one in the right operand
// of '&&' or '||' at that operand's end, since each runs on some paths only.
// *********************

// Is this expression a temporary whose death does something: a value made
// here -- a call's result, a literal, an allocation, a block's or an 'if''s
// value, a conversion -- rather than read out of a place that keeps it
// (flowIsLvalRead)? An assignment's value is what it stored, which the target
// keeps.
static int flowIsTemp(INode *node) {
    if (!isExpNode(node) || flowIsLvalRead(node))
        return 0;
    switch (node->tag) {
    case AssignTag:
    case SwapTag:
    case VarDclTag:
    case TempTag:
    case RefCountTag:
    case HollowTag:
    case DropFlagTag:
    case NilLitTag:
    case NullLitTag:
    case ULitTag:
    case FLitTag:
    case StringLitTag:
    case SizeofTag:
    case AbsenceTag:
    case UnknownTag:
        return 0;
    // A compound assignment's value is what it stored, which its target keeps:
    // a move type has no second owner to give a temporary, whose end would
    // finalize it under the target
    case BlockTag:
        if ((node->flags & FlagOpAssgnBlk) && iexpIsMove(node))
            return 0;
        break;
    case FnCallTag:
        if (fnCallIsNever(node))
            return 0;
        break;
    default:
        break;
    }
    INode *vtype = ((IExpNode *)node)->vtype;
    return vtype != NULL && vtype != unknownType && itypeNeedsFinal(vtype);
}

static void flowTempWrap(INode **nodep) {
    TempNode *temp;
    newNode(temp, TempNode, TempTag);
    inodeLexCopy((INode *)temp, *nodep);
    temp->vtype = ((IExpNode *)*nodep)->vtype;
    temp->exp = *nodep;
    temp->moved = NULL;
    temp->walkvar = NULL;
    temp->kept = 0;
    temp->takes = 0;
    *nodep = (INode *)temp;
}

// A temporary that dies with its statement holds its value as a variable would,
// so the value is moved into it: an owner an 'if' or a block hands it moves out
// of its source, which would otherwise release it a second time
// ('(if c {a} else {b}).n'), and each element of a tuple literal is moved or
// copied into it. A call's result or a literal has no source to move, and a
// value that copies was counted by the branch that gave it.
static void flowTempTake(INode **nodep) {
    INode *value = *nodep;
    while (value->tag == CastTag && flowCastCarries(value))
        value = ((CastNode *)value)->exp;
    // Only these hand on what a source holds. Any other value is made here, or
    // has had its operand taken where it was walked (a lock's guard)
    int takes = value->tag == VTupleTag
        || ((value->tag == IfTag || value->tag == BlockTag) && flowValueMoves(*nodep));
    if (takes)
        flowHandleMoveOrCopy(nodep);
    flowTempWrap(nodep);
    ((TempNode *)*nodep)->takes = takes;
}

// Is this a value an 'if', a block (a 'match' and a loop included) or a tuple
// literal hands on, through any carrying conversion?
static int flowIsBranchValue(INode *node) {
    while (node->tag == CastTag && flowCastCarries(node))
        node = ((CastNode *)node)->exp;
    return node->tag == VTupleTag || node->tag == IfTag || node->tag == BlockTag;
}

// Such a value with nothing to finalize holds its source as a variable would
// too: whether a program compiles must not change when a type gains a 'final',
// so an owner it hands on moves into it all the same. Nothing is released
// there, so the temporary is 'kept' and only the loan walk sees it (as a
// move). A borrow the arms hand on (a non-owning reference) is lent again where
// it is used and moves nothing, nor does a compound assignment's value, which
// its target keeps. Returns whether it wrapped the value.
static int flowTempHold(INode **nodep) {
    INode *node = *nodep;
    if (!isExpNode(node) || !flowIsBranchValue(node))
        return 0;
    if (node->tag == BlockTag && (node->flags & FlagOpAssgnBlk))
        return 0;
    INode *vtype = ((IExpNode *)node)->vtype;
    if (vtype == NULL || vtype == unknownType || !flowValueMoves(node))
        return 0;
    INode *type = iexpGetTypeDcl(node);
    if ((type->tag == RefTag || type->tag == ArrayRefTag || type->tag == VirtRefTag)
        && !regionIsOwning(((RefNode *)type)->region))
        return 0;
    flowHandleMoveOrCopy(nodep);
    flowTempWrap(nodep);
    ((TempNode *)*nodep)->takes = 1;
    ((TempNode *)*nodep)->kept = 1;
    return 1;
}

void flowTempRead(INode **nodep) {
    if (flowIsTemp(*nodep))
        flowTempTake(nodep);
    else
        flowTempHold(nodep);
}

// The base of an assignment's target, '(if c {a} else {b}).n = 5': the value
// is a temporary the store writes into, as when it is read
void flowTempTarget(INode **nodep) {
    if (isExpNode(*nodep) && flowIsBranchValue(*nodep))
        flowTempRead(nodep);
}

void flowTempBorrowed(INode **nodep) {
    INode *node = *nodep;
    if (flowIsTemp(node)) {
        flowTempTake(nodep);
        return;
    }
    if (flowTempHold(nodep))
        return;
    // A constant literal is kept in a constant global
    if (!isExpNode(node) || flowIsLvalRead(node) || node->tag == TempTag || borrowIsConstLit(node)
        || (node->tag == FnCallTag && fnCallIsNever(node)))
        return;
    flowTempWrap(nodep);
    ((TempNode *)*nodep)->kept = 1;
}

// Does this cast's value hold what its operand held, so that the operand is
// not a temporary of its own? A recast does, unless it lends an owner as a
// borrowed reference; a conversion does only into an owning virtual
// reference (flowCastCarries).
static int flowCastHandsOn(INode *cast) {
    if (!flowCastCarries(cast))
        return 0;
    INode *to = iexpGetTypeDcl(cast);
    if (to->tag == PtrTag)
        return 0;
    return !((to->tag == RefTag || to->tag == ArrayRefTag || to->tag == VirtRefTag)
        && itypeGetTypeDcl(((RefNode *)to)->region) == borrowRef);
}

// Load a reference that a value is about to be read through, and refuse the
// read when the reference's permission grants none. The reference's own
// permission governs what may be done through it, whatever the permission of
// the binding that holds it -- the read-side twin of the MayWrite test in
// assignlvalrtype. A pointer carries no permission and is not checked here.
void flowLoadThroughRef(FlowState *fstate, INode **refp) {
    flowLoadValue(fstate, refp);
    // A temporary read through, or read a field or an element of, is
    // finalized once its statement is done with it: '*make()', 'make().x'
    flowTempRead(refp);
    RefNode *reftype = (RefNode *)iexpGetTypeDcl(*refp);
    if ((reftype->tag == RefTag || reftype->tag == ArrayRefTag || reftype->tag == VirtRefTag)
        && !(permGetFlags(reftype->perm) & MayRead)) {
        if (permIsLock(reftype->perm))
            permLockRefused(*refp, reftype->perm, "read");
        else
            errorMsgNode(*refp, ErrorNoRead, "This reference's permission does not allow reading the value it points to");
    }
}

// An initializer's 'self: &new' is the one path to memory that holds no value
// until the init writes one, and that the construction running the init holds
// once it returns. So it is reached only through itself, and only once filled:
// '*self' read or written, a field of it, a method called on it, each refused
// before '*self = value' has filled it on every path (VarUnfilled, joined by
// union as every flag is). Any other use -- passed, stored, copied, returned --
// is refused, as it would let the reference outlive the init.
int flowThroughSelf = 0;

int flowNewSelfVar(VarDclNode *var) {
    if (var == NULL || var->tag != VarDclTag || var->namesym != selfName || var->vtype == NULL)
        return 0;
    RefNode *type = (RefNode *)itypeGetTypeDcl(var->vtype);
    return type->tag == RefTag && type->perm && itypeGetTypeDcl(type->perm) == (INode *)newPerm;
}

VarDclNode *flowNewSelf(INode *node) {
    while (node->tag == CastTag)
        node = ((CastNode *)node)->exp;
    if (!isNameUseNode(node) || !isExpNode(node))
        return NULL;
    VarDclNode *var = (VarDclNode *)((NameUseNode *)node)->dclnode;
    return flowNewSelfVar(var) ? var : NULL;
}

void flowNewSelfThrough(FlowState *fstate, INode **selfp) {
    int svthrough = flowThroughSelf;
    flowThroughSelf = 1;
    flowLoadValue(fstate, selfp);
    flowThroughSelf = svthrough;
}

int flowNewSelfFill(INode *lval) {
    if (lval->tag != DerefTag)
        return 0;
    VarDclNode *self = flowNewSelf(((StarNode *)lval)->vtexp);
    if (self == NULL || !(self->flowtempflags & VarUnfilled))
        return 0;
    // What it held was never a value, so nothing is finalized as it is replaced
    lval->flags |= FlagFirstAssign;
    flowVarSetFlags(self, self->flowtempflags & (0xFFFF - VarUnfilled), self->hollowed);
    return 1;
}

// Reported at 'self', once: the return at the end of a body is one the
// compiler wrote, with no place in the source of its own
void flowNewSelfReturn(FlowState *fstate, INode *at) {
    Nodes *parms = fstate->fnsig->parms;
    VarDclNode *self = parms->used ? (VarDclNode *)nodesGet(parms, 0) : NULL;
    if (self == NULL || !(self->flowtempflags & VarUnfilled))
        return;
    errorMsgNode((INode *)self, ErrorInitSelf,
        "This init can return before '*self = value' fills self on every path, which would leave its construction holding no value.");
    self->flowtempflags &= 0xFFFF - VarUnfilled;
}

// Perform data flow analysis on a node whose value we intend to load
// At minimum, we check that any expression node holds an accessible, "readable" value
void flowLoadValue(FlowState *fstate, INode **nodep) {
    // Handle specific nodes here - lvals (read check) + literals + fncall
    // fncall + literals? do not need copy check - it can return
    if (isNameUseNode(*nodep) && isExpNode(*nodep)) {
        nameuseFlow(fstate, (NameUseNode**)nodep);
        return;
    }
    switch ((*nodep)->tag) {
    case BlockTag:
        blockFlow(fstate, (BlockNode **)nodep); break;
    case IfTag:
        ifFlow(fstate, (IfNode **)nodep); break;
    case AssignTag:
        assignFlow(fstate, (AssignNode **)nodep); break;
    case FnCallTag:
        fnCallFlow(fstate, (FnCallNode**)nodep);
        break;
    case ArrayBorrowTag:
    case BorrowTag:
        borrowFlow(fstate, (RefNode **)nodep);
        break;
    case AllocateTag:
        allocateFlow(fstate, (RefNode **)nodep);
        break;
    case VTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        uint32_t index = 0;
        uint16_t inflight = fstate->inflightcnt;
        uint8_t keep = flowGateOperandsKeep(fstate);
        for (nodesFor(((TupleNode *)*nodep)->elems, cnt, nodesp)) {
            flowGateOperandNext(fstate, *nodesp);
            flowLoadValue(fstate, nodesp);
            flowGateOperand(fstate, *nodesp);
        }
        flowGateJoin(fstate, ((TupleNode *)*nodep)->elems);
        flowGateHeld(fstate, ((TupleNode *)*nodep)->elems, 0);
        flowGateOperandsEnd(fstate, inflight, keep);
        break;
    }
    case DerefTag:
        derefFlow(fstate, (StarNode**)nodep);
        break;
    case ArrIndexTag:
        fnCallArrIndexFlow(fstate, (FnCallNode**)nodep);
        break;
    case FldAccessTag:
        fnCallFldAccessFlow(fstate, (FnCallNode**)nodep);
        break;
    case CastTag: case IsTag:
        flowLoadValue(fstate, &((CastNode *)*nodep)->exp);
        if ((*nodep)->tag == CastTag) {
            flowGateBoxed(fstate, *nodep);
            flowGateNarrow(fstate, *nodep);
        }
        // A raw pointer made of a borrow carries no permission: what it
        // points at may be written through it (VarLendWritable)
        if ((*nodep)->tag == CastTag && iexpGetTypeDcl(*nodep)->tag == PtrTag) {
            INode *operand = ((CastNode *)*nodep)->exp;
            while (operand->tag == CastTag)
                operand = ((CastNode *)operand)->exp;
            if (operand->tag == BorrowTag || operand->tag == ArrayBorrowTag)
                flowLendNote(((RefNode *)operand)->vtexp, 1);
        }
        // A lock's guard is a new owner of the value its operand points at:
        // the operand is copied in, counted, or a temporary moved in
        // (borrowLockPlace), and the guard is the temporary
        if ((*nodep)->tag == CastTag && ((*nodep)->flags & FlagLockAcquire)) {
            flowHandleMoveOrCopy(&((CastNode *)*nodep)->exp);
            break;
        }
        // An operand the cast does not hand on -- an owner lent as a borrowed
        // reference, a value tested or converted -- is a temporary
        if ((*nodep)->tag == IsTag || !flowCastHandsOn(*nodep))
            flowTempRead(&((CastNode *)*nodep)->exp);
        break;
    case TempTag:
        break;
    // A seam: what is awaited runs before it, and the 'await' takes its
    // value, as a call takes an argument. What the seam does is the loan
    // walk's (flowpath.c, pwSeam), which walks every function holding one
    // (fnDclTypeCheck); this walk notes where they are
    case AwaitTag:
    {
        AwaitNode *await = (AwaitNode *)*nodep;
        flowLoadValue(fstate, &await->exp);
        flowHandleMoveOrCopy(&await->exp);
        if (fstate->awaits == NULL)
            fstate->awaits = newNodes(4);
        nodesAdd(&fstate->awaits, (INode *)await);
        flowSeamHollow(fstate, &await->hollowed);
        break;
    }
    // A generator's seam: the result 'next' gives is made, as a return's value
    // is, and the loan walk applies the seam's rules (flowpath.c, pwYield)
    case YieldTag:
    {
        YieldNode *yield = (YieldNode *)*nodep;
        flowLoadValue(fstate, &yield->exp);
        flowHandleMoveOrCopy(&yield->exp);
        if (fstate->yields == NULL)
            fstate->yields = newNodes(4);
        nodesAdd(&fstate->yields, (INode *)yield);
        flowSeamHollow(fstate, &yield->hollowed);
        if (fstate->stepin)
            flowVarSetFlags(fstate->stepin, fstate->stepin->flowtempflags & (0xFFFF - (VarMoved | VarHollow)), NULL);
        break;
    }
    case NotLogicTag:
        flowLoadValue(fstate, &((LogicNode *)*nodep)->lexp);
        break;
    // A value taken apart: all of it moves into the node (a variable holding it
    // is dead afterwards, and nothing that does not own it may be taken apart),
    // and the fields not named die with the statement (generation)
    case DestructTag:
        flowLoadValue(fstate, &((DestructNode *)*nodep)->exp);
        flowHandleMoveOrCopy(&((DestructNode *)*nodep)->exp);
        break;
    case OrLogicTag: case AndLogicTag:
    {
        LogicNode *lnode = (LogicNode*)*nodep;
        flowLoadValue(fstate, &lnode->lexp);
        // The right operand runs on one path only
        ++flowDepth;
        flowLoadValue(fstate, &lnode->rexp);
        --flowDepth;
        break;
    }

    case TypeLitTag:
        typeLitFlow(fstate, (FnCallNode**)nodep);
        break;

    case ArrayLitTag:
        arrayLitFlow(fstate, (ArrayNode**)nodep);
        break;

    // A 'null' reaches here typed by every position that wants a value. One
    // whose value nothing wanted was never told which pointer it is.
    case NullLitTag:
        litAdoptNullType(nodep, unknownType);
        break;
    // A request's envelope, made where it is passed, from nothing a variable holds
    case AwaitReplyTag:
    case SizeofTag:
    case NilLitTag:
    case ULitTag:
    case FLitTag:
    case StringLitTag:
    case AbsenceTag:
    case UnknownTag:
        break;
    default:
        errorUnreachable(*nodep, "a value node data-flow analysis has no case for");
        break;
    }
}

// *********************
// Variable Info stack for data flow analysis
//
// As we traverse the IR nodes, this tracks what we know about a variable in each block:
// - Has it been initialized (and used)?
// - Has it been moved and has it not been moved?
// *********************

// An entry for a local declared name, in which we preserve its flow flags
typedef struct {
    VarDclNode *node;    // The variable declaration node
    int16_t flags;       // The preserved flow flags
} VarFlowInfo;

VarFlowInfo *gVarFlowStackp = NULL;
size_t gVarFlowStackSz = 0;
size_t gVarFlowStackPos = 0;

// Add a just declared variable to the data flow stack
void flowAddVar(VarDclNode *varnode) {
    // Ensure we have room for another variable
    if (gVarFlowStackPos >= gVarFlowStackSz) {
        if (gVarFlowStackSz == 0) {
            gVarFlowStackSz = 1024;
            gVarFlowStackp = (VarFlowInfo*)memAllocBlk(gVarFlowStackSz * sizeof(VarFlowInfo));
            memset(gVarFlowStackp, 0, gVarFlowStackSz * sizeof(VarFlowInfo));
            gVarFlowStackPos = 0;
        }
        else {
            // Double table size, copying over old data
            VarFlowInfo *oldtable = gVarFlowStackp;
            size_t oldsize = gVarFlowStackSz;
            gVarFlowStackSz <<= 1;
            gVarFlowStackp = (VarFlowInfo*)memAllocBlk(gVarFlowStackSz * sizeof(VarFlowInfo));
            memset(gVarFlowStackp, 0, gVarFlowStackSz * sizeof(VarFlowInfo));
            memcpy(gVarFlowStackp, oldtable, oldsize * sizeof(VarFlowInfo));
        }
    }
    VarFlowInfo *stackp = &gVarFlowStackp[gVarFlowStackPos++];
    stackp->node = varnode;
    stackp->flags = 0;
    varnode->flowdepth = flowDepth;
    varnode->flowlend |= VarLendSeen;
    // A match's binding by value may be the matched variable's own storage
    // (flowMatchInPlace), which one declared 'var' writes: so the matched
    // variable is noted as if borrowed to write
    INode *matched = flowMatchBound((INode *)varnode);
    if (matched && ((NameUseNode *)matched)->dclnode && ((NameUseNode *)matched)->dclnode->tag == VarDclTag)
        ((VarDclNode *)((NameUseNode *)matched)->dclnode)->flowlend |= VarLendBorrowed | VarLendWritable;
}

// A borrow of 'place' was walked: note it on the variable whose own storage
// holds the place (a field, tuple element or array element of it, any depth),
// and whether the borrow may write there (VarFlowLend). A place reached
// through a reference is no variable's storage, and nothing is noted.
void flowLendNote(INode *place, int writable) {
    while (1) {
        if (isNameUseNode(place) && isExpNode(place)) {
            INode *dcl = ((NameUseNode *)place)->dclnode;
            if (dcl && dcl->tag == VarDclTag)
                ((VarDclNode *)dcl)->flowlend |= VarLendBorrowed | (writable ? VarLendWritable : 0);
            return;
        }
        switch (place->tag) {
        case FldAccessTag:
        case ArrIndexTag:
        {
            INode *objfn = ((FnCallNode *)place)->objfn;
            uint16_t objtag = iexpGetTypeDcl(objfn)->tag;
            if (objtag != StructTag && objtag != TTupleTag && objtag != ArrayTag)
                return;
            place = objfn;
            break;
        }
        case CastTag:
            place = ((CastNode *)place)->exp;
            break;
        default:
            return;
        }
    }
}

// Does a borrow, of either kind, grant a permission that may write, or reach
// past permissions altogether? Only 'imm' and 'ro' write nothing.
int flowLendWritable(INode *borrow) {
    INode *type = iexpGetTypeDcl(borrow);
    INode *perm = (type->tag == RefTag || type->tag == ArrayRefTag) ? ((RefNode *)type)->perm : NULL;
    if (perm == NULL)
        return 1;
    perm = itypeGetTypeDcl(perm);
    return perm != (INode *)immPerm && perm != (INode *)roPerm;
}

// Start a new scope
size_t flowScopePush() {
    return gVarFlowStackPos;
}

// Is this variable where a part handed back is taken from? The same walk
// inwards, through elements and owning dereferences, that flowMoveSource
// takes to the variable it deactivates; a field is never on it, since nothing
// moves out of a field. 1 says the part is of the variable's own value; 2 says
// it was taken out through the variable, a local owning reference, which is
// then hollowed rather than handed back.
static int flowIsScopeResultOwner(INode *exp, VarDclNode *varnode) {
    INode *inner;
    switch (exp->tag) {
    case ArrIndexTag:
        inner = ((FnCallNode *)exp)->objfn; break;
    case DerefTag:
        inner = ((StarNode *)exp)->vtexp; break;
    case CastTag:
        return flowCastCarries(exp) ? flowIsScopeResultOwner(((CastNode *)exp)->exp, varnode) : 0;
    default:
        return isNameUseNode(exp) && isExpNode(exp) && ((NameUseNode *)exp)->dclnode == (INode *)varnode;
    }
    if (flowOwningLocal(inner) == varnode)
        return 2;
    return flowIsScopeResultOwner(inner, varnode);
}

// Is this variable's value the one being handed to the caller, and therefore
// not to be released as the scope ends?
// 'retexp' is the value being returned, or NULL where nothing is: NULL means
// nothing is exempt, not that nothing is released.
// A multi-value return hands back a value tuple, whose elements are exempt one
// by one -- the same walk returnFlowEscape does for the borrow check.
// The match is on the declaration the name resolves to, not on the name: a
// 'return' exempts from the whole function's stack, where an inner block's 'a'
// and an outer 'a' both sit, and only the one named is handed back.
// A part handed back out of what a local owning reference points at leaves the
// variable owning the allocation: it is not exempt, and the part is added to
// 'hollow', so that its release gives the memory back without the part.
static int flowIsScopeResult(INode *retexp, VarDclNode *varnode, Nodes **hollow) {
    if (retexp == NULL)
        return 0;
    if (retexp->tag == VTupleTag) {
        INode **elemp;
        uint32_t cnt;
        for (nodesFor(((TupleNode*)retexp)->elems, cnt, elemp)) {
            if (flowIsScopeResult(*elemp, varnode, hollow))
                return 1;
        }
        return 0;
    }
    // A recast hands back its operand: a local returned as its enrichment or
    // base, and an owner returned as an owning virtual reference
    if (retexp->tag == CastTag && flowCastCarries(retexp))
        return flowIsScopeResult(((CastNode *)retexp)->exp, varnode, hollow);
    // A move-typed element handed back moves out of the variable that holds
    // it, which as for any move out of an element no longer owns the whole:
    // releasing it would finalize the element a second time, in the caller. A
    // copied element leaves the variable owning everything it held. A field
    // handed back was refused (flowRefuseMoveField), so it exempts nothing.
    if ((retexp->tag == ArrIndexTag || retexp->tag == DerefTag) && iexpIsMove(retexp)) {
        int owner = flowIsScopeResultOwner(retexp, varnode);
        if (owner == 2) {
            if (*hollow == NULL)
                *hollow = newNodes(2);
            nodesAdd(hollow, retexp);
            return 0;
        }
        // A dereference handed back is exempt only as a hollowing: what a
        // value's own element points at still belongs to that value's release
        return retexp->tag == DerefTag ? 0 : owner;
    }
    // A block or an 'if' used as a move value hands back what its final
    // expression, its breaks or its branches do, so what it hands back is matched
    // as if handed back directly. A local handed back on only some of those
    // paths is exempt on all of them: it leaks on the others rather than being
    // finalized twice on these, as a conditional move does.
    if (flowValueMoves(retexp)) {
        switch (retexp->tag) {
        case BlockTag:
        {
            BlockNode *blk = (BlockNode *)retexp;
            INode **nodesp;
            uint32_t cnt;
            INode *last = blk->stmts->used > 0 ? nodesLast(blk->stmts) : NULL;
            if (last != NULL && last->tag == BlockRetTag
                && flowIsScopeResult(((BreakRetNode *)last)->exp, varnode, hollow))
                return 1;
            if (blk->breaks) {
                for (nodesFor(blk->breaks, cnt, nodesp)) {
                    if ((*nodesp)->tag == BreakTag
                        && flowIsScopeResult(((BreakRetNode *)*nodesp)->exp, varnode, hollow))
                        return 1;
                }
            }
            return 0;
        }
        case IfTag:
        {
            INode **nodesp;
            uint32_t cnt;
            for (nodesFor(((IfNode *)retexp)->condblk, cnt, nodesp)) {
                nodesp++; cnt--;
                if (flowIsScopeResult(*nodesp, varnode, hollow))
                    return 1;
            }
            return 0;
        }
        default:
            break;
        }
    }
    if (!(isNameUseNode(retexp) && isExpNode(retexp)))
        return 0;
    INode *named = ((NameUseNode *)retexp)->dclnode;
    if (named == (INode *)varnode)
        return 1;
    // A match's binding handed back hands back the matched value
    INode *matched = flowMatchBound(named);
    return matched ? flowIsScopeResult(matched, varnode, hollow) : 0;
}

// A hollow release of a variable, as it stands now: the moves that hollowed it
// so far are copied, since a later exit or reassignment sees a different set
HollowNode *flowNewHollow(VarDclNode *var) {
    HollowNode *hnode;
    newNode(hnode, HollowNode, HollowTag);
    hnode->vtype = (INode *)newVoidNode();
    hnode->exp = NULL;
    hnode->var = var;
    hnode->moved = newNodes(2);
    hnode->test = 0;
    if (var->flowtempflags & VarHollow) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(var->hollowed, cnt, nodesp))
            nodesAdd(&hnode->moved, *nodesp);
    }
    return hnode;
}

// What a seam finds hollow: each variable hollowed on some path to it, with the
// moves that reach it. A record's drop, and a generator's, releases such an
// owner without those alone; a move written after the seam has not happened
// there. A seam met again (a loop's second walk) keeps the moves of both.
static void flowSeamHollow(FlowState *fstate, Nodes **hollowed) {
    INode **nodesp;
    uint32_t cnt;
    if (fstate->hollowvars == NULL)
        return;
    for (nodesFor(fstate->hollowvars, cnt, nodesp)) {
        VarDclNode *var = (VarDclNode *)*nodesp;
        if (!(var->flowtempflags & VarHollow))
            continue;
        HollowNode *seen = NULL;
        if (*hollowed) {
            INode **hp;
            uint32_t hcnt;
            for (nodesFor(*hollowed, hcnt, hp)) {
                if (((HollowNode *)*hp)->var == var)
                    seen = (HollowNode *)*hp;
            }
        }
        if (seen == NULL) {
            if (*hollowed == NULL)
                *hollowed = newNodes(2);
            nodesAdd(hollowed, (INode *)flowNewHollow(var));
            continue;
        }
        INode **mp;
        uint32_t mcnt;
        for (nodesFor(var->hollowed, mcnt, mp)) {
            if (!flowNodesHas(seen->moved, *mp))
                nodesAdd(&seen->moved, *mp);
        }
    }
}

// A release that runs only when the variable's drop flag holds 'state'
static INode *flowDropFlagTest(VarDclNode *var, INode *release, uint8_t state) {
    DropFlagNode *test;
    newNode(test, DropFlagNode, DropFlagTag);
    test->vtype = (INode *)newVoidNode();
    test->release = release;
    test->var = var;
    test->state = state;
    return (INode *)test;
}

INode *flowLockGive(VarDclNode *guard, INode *at) {
    INode *give = flowDropFlagTest(guard, NULL, DropFlagWhole);
    give->flags |= FlagLockGive;
    inodeLexCopy(give, at);
    return give;
}

static void flowListAdd(Nodes **varlist, INode *node) {
    if (*varlist == NULL)
        *varlist = newNodes(4);
    nodesAdd(varlist, node);
}

void flowVarRelease(VarDclNode *var, INode *dropat, int whole, int hollow, Nodes *hollowed, Nodes *extra,
    int test, Nodes **varlist) {
    INode **nodesp;
    uint32_t cnt;
    var->flowlend |= VarLendReleased;
    if (hollow) {
        // A local owning reference out of whose referent a part was moved, or
        // is handed back here, is released without what moved
        HollowNode *hnode = flowNewHollow(var);
        hnode->moved = newNodes(2);
        if (hollowed) {
            for (nodesFor(hollowed, cnt, nodesp))
                nodesAdd(&hnode->moved, *nodesp);
        }
        if (extra) {
            for (nodesFor(extra, cnt, nodesp))
                nodesAdd(&hnode->moved, *nodesp);
        }
        flowListAdd(varlist, test ? flowDropFlagTest(var, (INode *)hnode, DropFlagHollow) : (INode *)hnode);
    }
    if (!whole)
        return;
    // A struct or an enum dies through its drop: a call to it is listed.
    // Anything else with anything to do as it dies -- an owning reference,
    // a tuple or an array of values that finalize or own -- is listed
    // itself, and generation finalizes it in place (genlFinalizeAt).
    INode *vartype = var->vtype;
    INode *dropfn = itypeGetDropFnDcl(vartype);
    INode *release = NULL;
    if (dropfn == NULL) {
        if (itypeNeedsFinal(vartype))
            release = (INode *)var;
    }
    else {
        FnCallNode *dropfncall = newFnCallLower(dropat, dropfn, 1);
        INode *dropnameuse = (INode*)newNameUseFromDclNode((INode*)var, dropat);
        INode *borrow = newBorrowMutRef(dropnameuse, ((IExpNode*)var)->vtype, (INode*)uniPerm);
        nodesAdd(&dropfncall->args, borrow);
        release = (INode *)dropfncall;
    }
    if (release)
        flowListAdd(varlist, test ? flowDropFlagTest(var, release, DropFlagWhole) : release);
}

int flowIsScopeResultOf(INode *retexp, VarDclNode *varnode, Nodes **hollow) {
    return flowIsScopeResult(retexp, varnode, hollow);
}

// Does the scope being left (the variables from 'startpos' up) hand one of its
// own variables back whole as 'retexp'? Such a variable is exempt from the
// scope's release (flowScopeDealias), so its holder goes to the receiver as it
// is; any other copy handed out of the scope is a new holder.
int flowScopeHandsBack(size_t startpos, INode *retexp) {
    size_t pos = gVarFlowStackPos;
    while (pos > startpos) {
        VarFlowInfo *avar = &gVarFlowStackp[--pos];
        Nodes *hollow = NULL;
        if (flowIsScopeResult(retexp, avar->node, &hollow))
            return 1;
    }
    return 0;
}

// Create de-alias list of all own/Rc reference variables (except the retexp name(s))
// A drop call built here is positioned on the result expression, and on 'lexnode'
// -- the jump that ends the scope -- where there is no result expression to take
// a position from. A 'continue' hands back no value, so it is the jump or nothing.
void flowScopeDealias(size_t startpos, Nodes **varlist, INode *retexp, INode *lexnode) {
    INode *dropat = retexp != NULL ? retexp : lexnode;
    size_t pos = gVarFlowStackPos;
    while (pos > startpos) {
        VarFlowInfo *avar = &gVarFlowStackp[--pos];
        // A variable that was never given a value owns nothing, so there is
        // nothing to release or finalize: freeing its storage, or running a
        // drop fn over it, would act on garbage.
        if (!(avar->node->flowtempflags & VarInitialized))
            continue;
        // A match's binding owns nothing: the matched value's variable does
        if (flowMatchBound((INode *)avar->node))
            continue;
        // Stopgap: a variable whose value was moved out no longer owns it, so
        // releasing or finalizing it here would act on the new owner's value a
        // second time. VarMoved, like VarInitialized, is the state at scope exit
        // rather than at each program point, so a value moved on only one
        // branch is skipped on all of them -- that leaks rather than
        // double-frees -- and one assigned on only one branch is released on
        // all of them. Precise deactivation belongs to the region redesign.
        if (avar->node->flowtempflags & VarMoved)
            continue;
        // A variable the scope hands back is the caller's to release or finalize,
        // whether it owns a region reference or is a value the drop fn finalizes.
        Nodes *hollow = NULL;
        if (flowIsScopeResult(retexp, avar->node, &hollow))
            continue;
        int hollowed = (avar->node->flowtempflags & VarHollow) || hollow;
        flowVarRelease(avar->node, dropat, !hollowed, hollowed,
            (avar->node->flowtempflags & VarHollow) ? avar->node->hollowed : NULL, hollow, 0, varlist);
    }
}

// Back out of current scope
void flowScopePop(size_t startpos) {
    gVarFlowStackPos = startpos;
}

// *********************
// The gate: which functions hold a borrow in a way only a walk following each
// path could check. It is set as this walk goes, at O(1) per node (a type's
// answer is remembered, itypeCarriesBorrow), and nothing reads it yet.
// *********************

int flowGateCountAll = 0;
int flowGpu = 0;

const char *flowGpuExternMsg =
    "In GPU code a function defined elsewhere cannot be called, '%s': a GPU has no operating system and no C library, so no input or output, files, sockets or allocator. Only the C library's math is there (sqrt, sin, cos, tan, asin, acos, atan, atan2, exp, log, pow, fabs, floor, ceil, fmod, and their float forms).";

// Whether a call of 'callee', taking 'nargs' arguments, is to a function
// defined elsewhere that a GPU has none of: any 'extern' function but core's
// own, whose 'panic' a GPU records, and the C library's math, which it lowers
// to its own instructions (genlGpuMath)
int flowGpuExternRefused(FnDclNode *callee, unsigned nargs) {
    if (!(callee->dclinfo.facts & DclExternal))
        return 0;
    ModuleNode *mod = dclInfoGetModule((INode*)callee);
    if (mod && strcmp(&mod->namesym->namestr, "core") == 0)
        return 0;
    if (callee->dclinfo.facts & DclCName) {
        char symbol[2048];
        nameSymbol(symbol, (INode*)callee);
        if (genlGpuIsMathSymbol(symbol, nargs))
            return 0;
    }
    return 1;
}

// Whether 'node' is written in GPU code that the refusal of what a GPU lacks
// reads: any code of a GPU compile but core's own, whose regions are written
// with the owners and the allocator that a kernel is refused (core's
// 'inline fn alloc', 'Uni' and 'Rc' themselves), and are reached only by an
// allocation or an owner that is refused where it is written
int flowGpuRefuses(INode *node) {
    if (!flowGpu)
        return 0;
    // A node the compiler made has no place to report at
    const char *url = node->lexer ? node->lexer->url : NULL;
    if (url == NULL)
        return 0;
    size_t len = strlen(url);
    const char *tail = "core/src/core.cone";
    size_t tlen = strlen(tail);
    if (len < tlen)
        return 1;
    for (size_t i = 0; i < tlen; ++i) {
        char c = url[len - tlen + i];
        if (c == '\\')
            c = '/';
        if (c != tail[i])
            return 1;
    }
    int incore = len == tlen || url[len - tlen - 1] == '/' || url[len - tlen - 1] == '\\';
    return !incore;
}

// Functions walked, functions gated, and functions each trigger fired in
static uint32_t flowGateFns = 0;
static uint32_t flowGateGated = 0;
static uint32_t flowGateByTrigger[7] = { 0, 0, 0, 0, 0, 0, 0 };

// Is this type (a declaration) a bare borrowed reference?
static int flowGateIsBorrowRef(INode *typedcl) {
    return (typedcl->tag == RefTag || typedcl->tag == ArrayRefTag || typedcl->tag == VirtRefTag)
        && itypeGetTypeDcl(((RefNode *)typedcl)->region) == borrowRef;
}

// A name standing for a type, resolved to what it names; any other type node
// as it is
static INode *flowGateTypeDcl(INode *type) {
    return (type->tag == NameUseTag || type->tag == AliasDclTag) && isTypeNode(type)
        ? itypeGetTypeDcl(type) : type;
}

void flowStateInit(FlowState *fstate, FnSigNode *fnsig) {
    fstate->fnsig = fnsig;
    fstate->scope = 1;
    fstate->gate = 0;
    fstate->inflightcnt = 0;
    fstate->inflightkeep = 0;
    fstate->dropgate = 0;
    fstate->jumped = 0;
    fstate->intrinsic = 0;
    fstate->awaits = NULL;
    fstate->stepin = NULL;
    fstate->hollowvars = NULL;
    fstate->yields = NULL;
    fstate->shapelend = 0;
    fstate->shapewrite = 0;
    fstate->shapeglobal = 0;
}

// A value handed out that carries a borrow: what it holds, and so how long it
// may live, only the walk knows -- a bare borrowed reference's scope number
// does not follow a borrow through a variable, a value holding it, or a call's
// by-value argument
void flowGateResultAsk(FlowState *fstate, INode *type) {
    if (itypeCarriesBorrow(flowGateTypeDcl(type)))
        fstate->gate |= FlowGateResult;
}

void flowGateCallAsk(FlowState *fstate, Nodes *args) {
    INode **argsp;
    uint32_t cnt;
    INode *storer = NULL;
    for (nodesFor(args, cnt, argsp)) {
        INode *type = ((IExpNode *)*argsp)->vtype;
        if (type->tag != RefTag && type->tag != VirtRefTag && type->tag != NameUseTag && type->tag != AliasDclTag)
            continue;
        RefNode *argtype = (RefNode *)flowGateTypeDcl(type);
        if ((argtype->tag == RefTag || argtype->tag == VirtRefTag) && itypeGetTypeDcl(argtype->region) == borrowRef
            && (permGetFlags(argtype->perm) & MayWrite)
            && itypeMayHoldStoredBorrow(argtype->vtexp)) {
            storer = *argsp;
            break;
        }
        // A value holding a writable borrow ('st(w, v)', 'w' a struct holding
        // a '&mut &R') may be stored through as well
        if (argtype->tag == StructTag && itypeWritableBorrowDepth((INode *)argtype, 1)) {
            storer = *argsp;
            break;
        }
    }
    if (storer == NULL)
        return;
    // A callee may store an argument's own borrow in what it borrows
    // ('link(&mut c)', pwSelfStored)
    for (nodesFor(args, cnt, argsp)) {
        if (itypeHandsSelfBorrow(((IExpNode *)*argsp)->vtype)) {
            fstate->gate |= FlowGateStore;
            return;
        }
    }
    for (nodesFor(args, cnt, argsp)) {
        if (*argsp != storer && itypeCarriesBorrow(((IExpNode *)*argsp)->vtype)) {
            fstate->gate |= FlowGateStore;
            return;
        }
    }
}

// The variable at the root of a borrowed or stored place, or NULL for one not
// rooted in a variable ('_' too). A place reached through a reference is keyed
// by that reference.
static VarDclNode *flowGatePlaceRoot(INode *place) {
    while (1) {
        if (isNameUseNode(place) && isExpNode(place)) {
            INode *dcl = ((NameUseNode *)place)->dclnode;
            return dcl && dcl->tag == VarDclTag ? (VarDclNode *)dcl : NULL;
        }
        switch (place->tag) {
        case FldAccessTag:
        case ArrIndexTag:
            place = ((FnCallNode *)place)->objfn;
            break;
        case DerefTag:
            place = ((StarNode *)place)->vtexp;
            break;
        case CastTag:
            place = ((CastNode *)place)->exp;
            break;
        default:
            return NULL;
        }
    }
}

// An owning reference recast to a borrowed one of the same kind: the lend a
// coercion makes of an owner wanted as a '&' or '&mut' (or a '&<' or '&<mut'),
// which the loan walk reads as a borrow of what the owner owns (pwIsOwnedLent)
static int flowGateIsOwnedLent(CastNode *cast) {
    if (cast->flags & FlagConvert)
        return 0;
    INode *to = iexpGetTypeDcl((INode *)cast);
    INode *from = iexpGetTypeDcl(cast->exp);
    return (to->tag == RefTag || to->tag == VirtRefTag || to->tag == ArrayRefTag)
        && (from->tag == to->tag || (to->tag == ArrayRefTag && from->tag == RefTag))
        && flowGateIsBorrowRef(to) && !flowGateIsBorrowRef(from);
}

void flowGateOperandAsk(FlowState *fstate, INode *operand) {
    // A borrow written or built as if written ('&mut *o'), or an owner lent
    // implicitly by a recast: either way a borrow waiting for its call
    INode *place = NULL;
    // An element of a slice borrowed, '&uni s[i]', is the index of a borrow of
    // the slice (borrowRefIndexDispatches): the borrow waiting is that one
    if (operand->tag == ArrIndexTag)
        operand = ((FnCallNode *)operand)->objfn;
    while (operand->tag == CastTag) {
        if (flowGateIsOwnedLent((CastNode *)operand)) {
            place = ((CastNode *)operand)->exp;
            break;
        }
        operand = ((CastNode *)operand)->exp;
    }
    if (place == NULL) {
        if (operand->tag != BorrowTag && operand->tag != ArrayBorrowTag)
            return;
        place = ((RefNode *)operand)->vtexp;
    }
    VarDclNode *root = flowGatePlaceRoot(place);
    if (root == NULL)
        return;
    if (fstate->inflightcnt == FlowInflightMax) {
        fstate->gate |= FlowGateInCall;
        return;
    }
    fstate->inflight[fstate->inflightcnt++] = root;
}

// A store reads nothing of its target's root ('l = v', 'l.f = v', 'a[i] = v'
// of an array), so no name use asks it: asked here as the use it is
void flowGateStoredAsk(FlowState *fstate, INode *place) {
    VarDclNode *root = flowGatePlaceRoot(place);
    if (root)
        flowGateUse(fstate, root);
}

// A value whose type carries a borrow made an owning virtual reference: the
// loan walk checks that every borrow it holds is global (pwValue)
void flowGateBoxedAsk(FlowState *fstate, INode *cast) {
    if (flowCastCarries(cast) && itypeCarriesBorrow(((IExpNode *)((CastNode *)cast)->exp)->vtype))
        fstate->gate |= FlowGateBoxed;
}

// A value carrying a borrow given to a field whose type holds only ''static'
// borrows: the loan walk checks that every borrow it holds is global
// (pwStaticOnly)
void flowGateStaticAsk(FlowState *fstate, INode *lit, uint32_t i, INode *val) {
    StructNode *strnode = (StructNode *)itypeGetTypeDcl(((IExpNode *)lit)->vtype);
    if (strnode == NULL || strnode->tag != StructTag || i >= strnode->fields.used)
        return;
    INode *fieldtype = ((IExpNode *)nodelistGet(&strnode->fields, i))->vtype;
    if (itypeCarriesBorrow(((IExpNode *)val)->vtype) && itypeCarriesBorrow(fieldtype)
            && !itypeCarriesEndingBorrow(fieldtype))
        fstate->gate |= FlowGateStatic;
}

// A literal (a struct, a tuple, an array, a closure's captures) of two or more
// values that may hold borrows, one of them a way to store (a writable borrow
// of something that can hold one, or a struct holding such): the loan walk
// asks what a call's arguments are asked (pwJoinStores)
void flowGateJoinAsk(FlowState *fstate, Nodes *elems) {
    uint32_t carrying = 0;
    int storer = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(elems, cnt, nodesp)) {
        INode *elem = (*nodesp)->tag == NamedValTag ? ((NamedValNode *)*nodesp)->val : *nodesp;
        INode *type = ((IExpNode *)elem)->vtype;
        if (type == NULL || !itypeCarriesBorrow(type))
            continue;
        ++carrying;
        INode *dcl = flowGateTypeDcl(type);
        if (itypeWritableBorrowDepth(dcl, 1))
            storer = 1;
        else if (dcl->tag == RefTag) {
            // a closure's capture of a variable holding a '&mut'
            INode *core = elem;
            while (core->tag == CastTag)
                core = ((CastNode *)core)->exp;
            if (core->tag == BorrowTag && ((RefNode *)core)->capture && itypeWritableBorrowDepth(((RefNode *)dcl)->vtexp, 1))
                storer = 1;
        }
    }
    if (carrying >= 2 && storer)
        fstate->gate |= FlowGateStore;
}

// How many types the two walks below may visit for one call; past it they answer yes, which
// only walks a function that need not be
#define FlowGateTypeVisits 256
static int flowGateVisits;

// Does a value of this type reach an owner others hold too and may write by ('Rc[mut]'),
// through the fields, elements and references it holds?
static int flowGateReachesOwner(INode *type, int depth) {
    type = type ? flowGateTypeDcl(type) : NULL;
    if (type == NULL || depth > 6)
        return 0;
    if (++flowGateVisits > FlowGateTypeVisits)
        return 1;
    INode **nodesp;
    uint32_t cnt;
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag: {
        RefNode *ref = (RefNode *)type;
        uint16_t flags = permWriterFlags(ref->perm);
        if (itypeGetTypeDcl(ref->region) != borrowRef && (flags & MayAlias) && !(flags & MayIntRefSum))
            return 1;
        // A borrowed trait object: what is behind it is not named, and may hold such an owner
        if (type->tag == VirtRefTag && itypeGetTypeDcl(ref->region) == borrowRef)
            return 1;
        return type->tag != VirtRefTag && flowGateReachesOwner(ref->vtexp, depth + 1);
    }
    case PtrTag:
        return flowGateReachesOwner(((StarNode *)type)->vtexp, depth + 1);
    case ArrayTag:
        return flowGateReachesOwner(arrayElemType(type), depth + 1);
    case TTupleTag:
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (flowGateReachesOwner(*nodesp, depth + 1))
                return 1;
        }
        return 0;
    case StructTag: {
        StructNode *st = (StructNode *)type;
        for (nodelistFor(&st->fields, cnt, nodesp)) {
            if (flowGateReachesOwner(((IExpNode *)*nodesp)->vtype, depth + 1))
                return 1;
        }
        if (st->derived) {
            for (nodesFor(st->derived, cnt, nodesp)) {
                if (flowGateReachesOwner(*nodesp, depth + 1))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

// Does a value of this type hold a borrowed reference, named in it: a result that hands
// back a view of something?
static int flowGateNamesBorrow(INode *type, int depth) {
    type = type ? flowGateTypeDcl(type) : NULL;
    if (type == NULL || depth > 5)
        return 0;
    if (++flowGateVisits > FlowGateTypeVisits)
        return 1;
    INode **nodesp;
    uint32_t cnt;
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        if (itypeGetTypeDcl(((RefNode *)type)->region) == borrowRef)
            return 1;
        return flowGateNamesBorrow(((RefNode *)type)->vtexp, depth + 1);
    case ArrayTag:
        return flowGateNamesBorrow(arrayElemType(type), depth + 1);
    case TTupleTag:
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (flowGateNamesBorrow(*nodesp, depth + 1))
                return 1;
        }
        return 0;
    case StructTag: {
        StructNode *st = (StructNode *)type;
        for (nodelistFor(&st->fields, cnt, nodesp)) {
            if (flowGateNamesBorrow(((IExpNode *)*nodesp)->vtype, depth + 1))
                return 1;
        }
        if (st->derived) {
            for (nodesFor(st->derived, cnt, nodesp)) {
                if (flowGateNamesBorrow(*nodesp, depth + 1))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

// A method called on a value that may change shape (a list, a string, a struct
// holding one: shapeinfer.h), returning a borrow, whose receiver is reached
// through a reference (or is one): another name for the value may change it
// while the borrow is held (reshape.h), which only the loan walk can follow. A
// receiver that is a plain local, or a field of one, has no other name.
void flowGateShapeAsk(FlowState *fstate, INode *node) {
    FnCallNode *call = (FnCallNode *)node;
    // A call whose result may borrow from what an argument reaches through a shared owner
    // ('first(&o)', 'o' an 'Rc[mut, List]') lends it too (flowpath.c, pwReachShared)
    flowGateVisits = 0;
    if (!fstate->shapelend && call->args && call->args->used > 0 && call->vtype && flowGateNamesBorrow(call->vtype, 0)) {
        INode *sig = iexpGetDerefTypeDcl(call->objfn);
        Nodes *parms = sig && sig->tag == FnSigTag ? ((FnSigNode *)sig)->parms : NULL;
        for (uint32_t i = 0; parms && i < parms->used; ++i) {
            // (a collection's own method lends its receiver, asked below)
            INode *parm = i == 0 && ((VarDclNode *)nodesGet(parms, 0))->namesym == selfName
                ? flowGateTypeDcl(((IExpNode *)nodesGet(parms, 0))->vtype) : NULL;
            INode *self = parm && parm->tag == RefTag ? flowGateTypeDcl(((RefNode *)parm)->vtexp) : NULL;
            if (self && self->tag == StructTag && ((StructNode *)self)->lends == LendsShapeChanging)
                continue;
            flowGateVisits = 0;
            // (a virtual call's receiver: its 'self' names the trait, not what is behind it)
            if ((i == 0 && (call->flags & FlagVDisp))
                    || flowGateReachesOwner(((IExpNode *)nodesGet(parms, i))->vtype, 0)) {
                fstate->shapelend = 1;
                flowGateShapeWrite(fstate, call->args);
                break;
            }
        }
    }
    if (call->args == NULL || call->args->used == 0 || !isNameUseNode(call->objfn)
        || !itypeCarriesBorrow(call->vtype))
        return;
    INode *fn = ((NameUseNode *)call->objfn)->dclnode;
    if (fn == NULL || fn->tag != FnDclTag || !(fn->flags & FlagMethFld) || ((FnDclNode *)fn)->vtype == NULL
        || ((FnDclNode *)fn)->vtype->tag != FnSigTag)
        return;
    Nodes *parms = ((FnSigNode *)((FnDclNode *)fn)->vtype)->parms;
    if (parms->used == 0 || ((VarDclNode *)nodesGet(parms, 0))->namesym != selfName)
        return;
    INode *recv = nodesGet(call->args, 0);
    INode *recvtype = ((IExpNode *)recv)->vtype;
    recvtype = recvtype ? flowGateTypeDcl(recvtype) : NULL;
    if (recvtype == NULL || recvtype->tag != RefTag)
        return;
    INode *container = flowGateTypeDcl(((RefNode *)recvtype)->vtexp);
    if (container->tag != StructTag)
        return;
    StructNode *st = (StructNode *)container;
    if (st->flags & (TraitType | EnumType))
        return;
    // (not the answer remembered for it, 'shapeinf': that is there only if something
    // asked before this function was checked. Whether it changes shape is the walk's)
    if (st->lends != LendsShapeChanging && st->lends != LendsLoaned)
        return;
    // A borrow of a plain local value's own place has no other name
    INode *place = recv;
    while (place->tag == CastTag && !(place->flags & FlagConvert))
        place = ((CastNode *)place)->exp;
    if (place->tag == BorrowTag) {
        place = ((RefNode *)place)->vtexp;
        for (;;) {
            if (place->tag == CastTag && !(place->flags & FlagConvert))
                place = ((CastNode *)place)->exp;
            else if (place->tag == FldAccessTag)
                place = ((FnCallNode *)place)->objfn;
            else if (place->tag == ArrIndexTag && flowGateTypeDcl(((IExpNode *)((FnCallNode *)place)->objfn)->vtype)->tag == ArrayTag)
                place = ((FnCallNode *)place)->objfn;
            else
                break;
        }
        if (isNameUseNode(place) && isExpNode(place)) {
            INode *dcl = ((NameUseNode *)place)->dclnode;
            if (dcl && dcl->tag == VarDclTag) {
                VarDclNode *var = (VarDclNode *)dcl;
                INode *vt = ((IExpNode *)dcl)->vtype ? flowGateTypeDcl(((IExpNode *)dcl)->vtype) : NULL;
                // A 'var' global is no plain local: any call may write it by its name
                if ((var->scope == 0 || (var->flags & FlagStatic)) && var->perm && (permGetFlags(var->perm) & MayWrite))
                    fstate->shapeglobal = 1;
                // (an actor's 'self' is a value that is reached through its handle)
                else if (vt && vt->tag != RefTag && vt->tag != ArrayRefTag && vt->tag != VirtRefTag && vt->tag != PtrTag
                        && var->namesym != selfName)
                    return;
            }
        }
    }
    // Reached through a reference, of a type some 'var' global reaches: the reference may be that
    // global, so the borrow is asked of every call (loanShapeGlobalView)
    if (reshapeMutGlobalsReach(container))
        fstate->shapeglobal = 1;
    // (a lend met after the first matters only for the global it may have been lent from, above)
    if (fstate->shapelend)
        return;
    fstate->shapelend = 1;
    flowGateShapeWrite(fstate, call->args);
}

// A call with an argument its callee may write through (a writable reference, or
// a value that may hold one): the only calls that can reshape what another
// name lent. A call handed nothing to write by could only do so through a global,
// which this does not gate on
void flowGateShapeWrite(FlowState *fstate, Nodes *args) {
    if (args == NULL)
        return;
    INode **argsp;
    uint32_t cnt;
    for (nodesFor(args, cnt, argsp)) {
        INode *type = ((IExpNode *)*argsp)->vtype;
        if (type == NULL)
            continue;
        INode *named = flowGateTypeDcl(type);
        if (((named->tag == RefTag || named->tag == ArrayRefTag) && (permGetFlags(((RefNode *)named)->perm) & MayWrite))
            || (named->tag == StructTag && ((StructNode *)named)->carriesborrow != CarriesBorrowNo)
            || named->tag == PtrTag || named->tag == VirtRefTag) {
            fstate->shapewrite = 1;
            if (fstate->shapelend)
                fstate->gate |= FlowGateShape;
            return;
        }
    }
}

static INode *flowGateLendOwner(INode *place, INode **result);

// The call an operand's value was returned by, through whatever is read, borrowed or
// built from it ('fwd(&*o)', '&*s.view()', 'H(s.view()).r'), or NULL. 'shared' is set
// where a borrow met on the way is one made into what an owner points at that another
// name may reach the way to ('&*(*s).o', '(&*(*s).o, 1).0'): naming the variable it
// was borrowed from is not the only way to free that
static FnCallNode *flowGateCallMade(INode *node, int *shared) {
    Nodes *parts;
    INode *result;
    for (;;) {
        switch (node->tag) {
        case NamedValTag:
            node = ((NamedValNode *)node)->val;
            break;
        case CastTag:
            if (flowGateIsOwnedLent((CastNode *)node) && flowGateLendOwner(node, &result))
                *shared = 1;
            node = ((CastNode *)node)->exp;
            break;
        case BorrowTag:
        case ArrayBorrowTag:
            if (flowGateLendOwner(node, &result))
                *shared = 1;
            node = ((RefNode *)node)->vtexp;
            break;
        case DerefTag:
            node = ((StarNode *)node)->vtexp;
            break;
        case FldAccessTag:
        case ArrIndexTag:
            node = ((FnCallNode *)node)->objfn;
            break;
        case FnCallTag: {
            FnCallNode *call = (FnCallNode *)node;
            INode *fn = isNameUseNode(call->objfn) ? ((NameUseNode *)call->objfn)->dclnode : NULL;
            if (fn == NULL || fn->tag != FnDclTag || ((FnDclNode *)fn)->value == NULL
                    || ((FnDclNode *)fn)->value->tag != IntrinsicTag)
                return call;
            parts = call->args;
            goto any;
        }
        case TypeLitTag:
            parts = ((FnCallNode *)node)->args;
            goto any;
        case ArrayLitTag:
            parts = ((ArrayNode *)node)->elems;
            goto any;
        case VTupleTag:
            parts = ((TupleNode *)node)->elems;
            goto any;
        default:
            return NULL;
        }
    }
any:
    for (uint32_t i = 0; parts && i < parts->used; ++i) {
        FnCallNode *call = flowGateCallMade(nodesGet(parts, i), shared);
        if (call)
            return call;
    }
    return NULL;
}

// May a 'var' global be another way to what the call 'made' lent its result from: one
// reaches what a reference it was handed points at, or it was handed no reference, so
// what it returned may be a view of a global itself?
static int flowGateGlobalMayFree(FnCallNode *made) {
    if (reshapeGlobalCount() == 0)
        return 0;
    int refs = 0;
    for (uint32_t i = 0; made->args && i < made->args->used; ++i) {
        INode *type = ((IExpNode *)nodesGet(made->args, i))->vtype;
        type = type ? flowGateTypeDcl(type) : NULL;
        if (type == NULL || (type->tag != RefTag && type->tag != ArrayRefTag && type->tag != VirtRefTag))
            continue;
        refs = 1;
        if (reshapeMutGlobalsReach(flowGateTypeDcl(((RefNode *)type)->vtexp)))
            return 1;
    }
    return !refs;
}

// Is a call handed, by this argument, a way to change what some other name lent: a
// writable reference or pointer, a value that may hold one, or one that reaches an
// owner? (A literal is none.)
static int flowGateHandsWrite(INode *arg) {
    INode *type = ((IExpNode *)arg)->vtype;
    if (type == NULL || arg->tag == StringLitTag || flowGateCarriesNone(type))
        return 0;
    INode *named = flowGateTypeDcl(type);
    if (((named->tag == RefTag || named->tag == ArrayRefTag) && (permGetFlags(((RefNode *)named)->perm) & MayWrite))
            || (named->tag == StructTag && ((StructNode *)named)->carriesborrow != CarriesBorrowNo)
            || named->tag == PtrTag || named->tag == VirtRefTag)
        return 1;
    flowGateVisits = 0;
    return flowGateReachesOwner(type, 0);
}

// A borrow is held, as an operand, while what comes after it is made, and no variable
// names it, so no trigger above sees it freed by another name: one a call returned
// ('two(fwd(&*o), {*o2 = n; 0})'), the 'let' form of which is a holder, or one made in
// place into what an owner points at that others may reach ('two(&*(*s).o, {(*s2).o = x; 0})',
// or the same wrapped, '(&*(*s).o, 1).0'). Where a later operand does more than read,
// the function is walked, for what frees it in between; and, for one a call returned,
// where the call itself is handed a way to write (or may write a 'var' global that
// reaches what the borrow points at). A borrow made in place that the call itself may
// free is flowGateLent's to ask
void flowGateHeldAsk(FlowState *fstate, Nodes *operands, int call) {
    for (uint32_t i = 0; i < operands->used; ++i) {
        INode *held = nodesGet(operands, i);
        INode *type = ((IExpNode *)held)->vtype;
        if (type == NULL || flowGateCarriesNone(type) || !itypeCarriesEndingBorrow(flowGateTypeDcl(type)))
            continue;
        int shared = 0;
        FnCallNode *made = flowGateCallMade(held, &shared);
        if (made == NULL && !shared)
            continue;
        int writes = 0;
        for (uint32_t j = i + 1; !writes && j < operands->used; ++j)
            writes = !flowGateOnlyReads(nodesGet(operands, j));
        for (uint32_t j = 0; call && made && !writes && j < operands->used; ++j)
            writes = j != i && flowGateHandsWrite(nodesGet(operands, j));
        if (call && made && !writes)
            writes = flowGateGlobalMayFree(made);
        if (writes) {
            fstate->gate |= FlowGateShape;
            return;
        }
    }
}

// Could what this place was borrowed through be freed before the borrow's last use: was
// it lent by a call (the only way into a collection's storage), or is it what an owner
// points at?
static int flowGatePlaceLent(INode *place) {
    while (1) {
        switch (place->tag) {
        case BorrowTag:
        case ArrayBorrowTag:
            place = ((RefNode *)place)->vtexp;
            break;
        case CastTag:
            place = ((CastNode *)place)->exp;
            break;
        case FldAccessTag:
            place = ((FnCallNode *)place)->objfn;
            break;
        case ArrIndexTag:
        case DerefTag: {
            INode *from = place->tag == DerefTag ? ((StarNode *)place)->vtexp : ((FnCallNode *)place)->objfn;
            INode *type = iexpGetTypeDcl(from);
            if ((type->tag == RefTag || type->tag == ArrayRefTag || type->tag == VirtRefTag) && !flowGateIsBorrowRef(type))
                return 1;
            place = from;
            break;
        }
        case FnCallTag:
            return 1;
        default:
            return 0;
        }
    }
}

// A call is lent what an owning reference points at ('run(&mut *t.task)'), the owner one
// others may share, of a type some 'var' global reaches: the global may be another way to
// that owner, and the callee may store over it by the global's name, freeing what it was
// lent. No other argument shows it, so the call itself has the function walked
void flowGateGlobalOwner(FlowState *fstate, FnCallNode *call) {
    Nodes *args = call->args;
    INode *callee = isNameUseNode(call->objfn) ? ((NameUseNode *)call->objfn)->dclnode : NULL;
    FnDclNode *calleefn = callee && callee->tag == FnDclTag ? (FnDclNode *)callee : NULL;
    INode **argsp;
    uint32_t cnt;
    for (nodesFor(args, cnt, argsp)) {
        INode *place = *argsp;
        INode *lent = iexpGetTypeDcl(place);
        if ((lent->tag != RefTag && lent->tag != ArrayRefTag && lent->tag != VirtRefTag) || !flowGateIsBorrowRef(lent))
            continue;
        // Down the way to what is lent. An owner on it is one dereferenced, or one converted
        // to the borrow ('t.task.run()')
        while (1) {
            INode *from;
            if (place->tag == BorrowTag || place->tag == ArrayBorrowTag)
                from = ((RefNode *)place)->vtexp;
            else if (place->tag == CastTag)
                from = ((CastNode *)place)->exp;
            else if (place->tag == FldAccessTag || place->tag == ArrIndexTag)
                from = ((FnCallNode *)place)->objfn;
            else if (place->tag == DerefTag)
                from = ((StarNode *)place)->vtexp;
            else
                break;
            if (place->tag == DerefTag || place->tag == CastTag) {
                INode *type = iexpGetTypeDcl(from);
                if ((type->tag == RefTag || type->tag == ArrayRefTag || type->tag == VirtRefTag)
                        && !flowGateIsBorrowRef(type)
                        && (permGetFlags(((RefNode *)type)->perm) & MayAliasWrite)
                        && (reshapeMutGlobalsReach(reshapeOwnerCont(type))
                            || (calleefn ? shapeCallRunsRecord(calleefn, reshapeOwnerCont(type))
                                // A function value or a virtual method may be any function, a recorded one too
                                : shapeRecordKeyKnown(reshapeOwnerCont(type))))) {
                    fstate->gate |= FlowGateShape;
                    return;
                }
            }
            place = from;
        }
    }
}

// The 'var' global a place is, or is in: down a borrow, a conversion, a field or an element
// to its name, which must be a global that can be written. A place reached through a reference
// is no such name here
static VarDclNode *flowGateGlobalPlace(INode *place) {
    while (1) {
        if (place->tag == BorrowTag || place->tag == ArrayBorrowTag)
            place = ((RefNode *)place)->vtexp;
        else if (place->tag == CastTag)
            place = ((CastNode *)place)->exp;
        else if (place->tag == FldAccessTag || place->tag == ArrIndexTag)
            place = ((FnCallNode *)place)->objfn;
        else
            break;
    }
    if (!isNameUseNode(place) || ((NameUseNode *)place)->dclnode == NULL || ((NameUseNode *)place)->dclnode->tag != VarDclTag)
        return NULL;
    VarDclNode *var = (VarDclNode *)((NameUseNode *)place)->dclnode;
    if (!(var->scope == 0 || (var->flags & FlagStatic)) || var->perm == NULL || !(permGetFlags(var->perm) & MayWrite))
        return NULL;
    return var;
}

// Is this argument type something callable: a function value ('&fn', 'fn'), a closure (a hidden
// struct, or a reference to one), or a virtual reference ('&<Trait', '&<fn'), which may carry
// one? Down references only: what a struct holds is not followed (so an allocator region's
// function, the panic hook, a callback in a field are not seen: a known limit, row 1160)
static int flowGateCallableType(INode *type, int depth) {
    if (type == NULL || depth > 4)
        return 0;
    type = flowGateTypeDcl(type);
    switch (type->tag) {
    case FnSigTag:
    case VirtRefTag:
        return 1;
    case RefTag:
    case ArrayRefTag:
    case PtrTag:
        return flowGateCallableType(((RefNode *)type)->vtexp, depth + 1);
    case StructTag:
        return closureOfStruct(type) != NULL;
    default:
        return 0;
    }
}

// A call of a function of another module, handed a borrow of a 'var' global of a module that is
// not the function's: the function's body was checked without that module's globals, so it
// could not know that what it was lent may be one, and a call it makes while it holds a view of
// it may store over the global by name. The borrow is of a type some 'var' global reaches. Sets
// '*cont' to that type (what the walk asks the call about). An argument is such a borrow when it
// is one of the global by name ('&gnames', '&gl.items'), or a reference variable the reader
// declared that holds one: at the gate ('argsets' NULL) any such variable may, in the walk
// ('argsets' is what each argument carries) one whose loan is of such a global does
int flowGateGlobalHanded(FnCallNode *call, struct PathSet **argsets, INode **cont) {
    if (call->args == NULL || reshapeGlobalCount() == 0 || !isNameUseNode(call->objfn))
        return 0;
    INode *callee = ((NameUseNode *)call->objfn)->dclnode;
    if (callee == NULL || callee->tag != FnDclTag)
        return 0;
    ModuleNode *calleemod = dclInfoGetModule(callee);
    INode **argsp;
    uint32_t cnt;
    // Only a call also handed something callable is asked: that is how unseen code reaches the
    // global by name from inside the callee. A call handed none ('items.push(x)', 'items[i]')
    // reaches only what its own body shows, which was checked
    int callable = 0;
    for (nodesFor(call->args, cnt, argsp)) {
        if (flowGateCallableType(((IExpNode *)*argsp)->vtype, 0)) {
            callable = 1;
            break;
        }
    }
    if (!callable)
        return 0;
    for (nodesFor(call->args, cnt, argsp)) {
        INode *type = ((IExpNode *)*argsp)->vtype;
        type = type ? flowGateTypeDcl(type) : NULL;
        if (type == NULL || (type->tag != RefTag && type->tag != ArrayRefTag) || !flowGateIsBorrowRef(type))
            continue;
        INode *referent = flowGateTypeDcl(((RefNode *)type)->vtexp);
        if (!reshapeMutGlobalsReach(referent))
            continue;
        VarDclNode *global = flowGateGlobalPlace(*argsp);
        if (global && dclInfoGetModule((INode *)global) != calleemod) {
            *cont = referent;
            return 1;
        }
        if (global || !isNameUseNode(*argsp) || ((NameUseNode *)*argsp)->dclnode == NULL
                || ((NameUseNode *)*argsp)->dclnode->tag != VarDclTag)
            continue;
        VarDclNode *var = (VarDclNode *)((NameUseNode *)*argsp)->dclnode;
        if (var->scope == 0 || !var->userlocal)
            continue;
        if (argsets == NULL || loanSetMutGlobalOutside(argsets[call->args->used - cnt], calleemod)) {
            *cont = referent;
            return 1;
        }
    }
    return 0;
}

// Does making this value do no more than read: names, literals, places and the
// built-in operators on them? Anything else may call, or store
int flowGateOnlyReads(INode *node) {
    if (isNameUseNode(node))
        return 1;
    switch (node->tag) {
    case ULitTag:
    case FLitTag:
    case NilLitTag:
    case StringLitTag:
        return 1;
    case CastTag:
        return flowGateOnlyReads(((CastNode *)node)->exp);
    case DerefTag:
        return flowGateOnlyReads(((StarNode *)node)->vtexp);
    case FldAccessTag:
        return flowGateOnlyReads(((FnCallNode *)node)->objfn);
    case ArrIndexTag:
    case FnCallTag: {
        FnCallNode *call = (FnCallNode *)node;
        if (node->tag == ArrIndexTag) {
            if (!flowGateOnlyReads(call->objfn))
                return 0;
        }
        else {
            if (!isNameUseNode(call->objfn))
                return 0;
            INode *fn = ((NameUseNode *)call->objfn)->dclnode;
            if (fn == NULL || fn->tag != FnDclTag || ((FnDclNode *)fn)->value == NULL
                || ((FnDclNode *)fn)->value->tag != IntrinsicTag)
                return 0;
        }
        INode **argsp;
        uint32_t cnt;
        if (call->args == NULL)
            return 1;
        for (nodesFor(call->args, cnt, argsp)) {
            if (!flowGateOnlyReads(*argsp))
                return 0;
        }
        return 1;
    }
    default:
        return 0;
    }
}

// 'x += e' is '{let tmp = &mut x; *tmp = *tmp + e}' (fnCallOpAssgn): the temporary
// holds the place's borrow while 'e' is made, and is no holder, so no trigger above
// asks about it ('l[i] += grow(&mut l)' on a local list marked nothing). Where the
// place is one a change could free, and 'e' does more than read, the function is
// walked, for what changes it before the store (flowpath.c, pwCompoundPlace)
void flowGateCompound(FlowState *fstate, INode *lval, INode *rval) {
    if (fstate->gate & FlowGateShape)
        return;
    VarDclNode *tmp = flowCompoundTemp(lval);
    if (tmp && flowGatePlaceLent(tmp->value) && !flowGateOnlyReads(rval))
        fstate->gate |= FlowGateShape;
}

// A place's address is made before its index, and used after. Where the place is
// one a change could free, and the index does more than read, the function is
// walked, for what changes it in between (flowpath.c, pwIndexStandIn). A narrowed
// variant, and a borrow held in a name, have marked the function already
void flowGateIndex(FlowState *fstate, INode *index) {
    if ((fstate->gate & FlowGateShape) || !flowGatePlaceLent(index))
        return;
    INode **argsp;
    uint32_t cnt;
    for (nodesFor(((FnCallNode *)index)->args, cnt, argsp)) {
        if (!flowGateOnlyReads(*argsp))
            fstate->gate |= FlowGateShape;
    }
}

// A swap makes its left side's address, then its right side, and only then uses both.
// Where the left side is a place a change could free, and the right does more than read,
// the function is walked, for what changes it in between (flowpath.c, pwSwap). Where an
// 'await' makes the right side first, the left is a plain path, with nothing to change
void flowGateSwap(FlowState *fstate, INode *lval, INode *rval) {
    if (flowGatePlaceLent(lval) && !flowGateOnlyReads(rval))
        fstate->gate |= FlowGateShape;
}

// A call lent what an owning reference points at ('run(&mut *t.task, &mut s)'), where
// others may reach the way to that owner: the callee, handed a way to write an owner of
// the type, may store over it and free what it was lent. The loan walk refuses such a
// call (flowpath.c, pwOwnerLent; reshape.h, reshapeCall), so the function is walked, its
// callees checked first. The way to write is another argument that reaches an owner of
// the type, or the lent argument itself, where what it points at leads back to one
// ('run(&mut *t.task)', 't.task.run()')

// Argument 'i' lends what an owner of type 'owner' points at
static void flowGateLentAsk(FlowState *fstate, FnCallNode *call, uint32_t i, INode *owner) {
    INode **argsp;
    uint32_t cnt;
    uint32_t j = 0;
    for (nodesFor(call->args, cnt, argsp)) {
        uint32_t k = j++;
        INode *type = ((IExpNode *)*argsp)->vtype;
        if (type == NULL)
            continue;
        INode *dcl = iexpGetTypeDcl(*argsp);
        if (k == i) {
            // The lent argument alone. A virtual call's receiver is not asked by the walk
            // (unless reshapeAskVirtualRecv); and under a unique owner, what the value owns
            // below itself is no way back
            if ((k == 0 && (call->flags & FlagVDisp) && !reshapeAskVirtualRecv) || reshapeOwnerAbove(owner, dcl))
                continue;
        }
        // A read-only virtual receiver (not a closure, which rcWalk asks already) is asked as a mutable one
        int ro = reshapeAskVirtualRecv && k == 0 && (call->flags & FlagVDisp) && type->tag == VirtRefTag
            && !(((RefNode *)type)->marks & RefMarkShapeKeeping);
        if (ro)
            rcRecvRO = type;
        unsigned bits = reshapeReach(type, owner, 1);
        rcRecvRO = NULL;
        // A value passed whole writes only what it holds by reference
        if (dcl->tag != RefTag && dcl->tag != ArrayRefTag && dcl->tag != VirtRefTag && dcl->tag != PtrTag)
            bits &= ReachBorrowed | ReachVirtual;
        if (bits) {
            fstate->gate |= FlowGateShape;
            return;
        }
    }
}

// The owner whose contents a borrow of 'place' (or an owner lent where a borrow is wanted)
// points into: the nearest owning reference dereferenced on the way, as the walk keeps it
// (Place.ownertype). NULL where there is none, or where nothing else reaches the way to it
// (a local that is the owner, or holds it by value or by unique owners): another way to
// store over that owner would be a borrow of the local, which other triggers see. A 'var'
// global as that other way is not asked here. 'result' is set to a call whose result the
// place is reached through
static INode *flowGateLendOwner(INode *place, INode **result) {
    INode *owner = NULL;
    *result = NULL;
    while (1) {
        INode *from;
        switch (place->tag) {
        case BorrowTag:
        case ArrayBorrowTag:
            place = ((RefNode *)place)->vtexp;
            continue;
        case CastTag:
            from = ((CastNode *)place)->exp;
            if (!flowGateIsOwnedLent((CastNode *)place)) {
                place = from;
                continue;
            }
            break;
        case FldAccessTag:
        case ArrIndexTag:
            from = ((FnCallNode *)place)->objfn;
            break;
        case DerefTag:
            from = ((StarNode *)place)->vtexp;
            break;
        case FnCallTag:
            *result = place;
            return NULL;
        default:
            return NULL;
        }
        INode *type = iexpGetTypeDcl(from);
        if (type->tag == RefTag || type->tag == ArrayRefTag || type->tag == VirtRefTag) {
            if (!flowGateIsBorrowRef(type)) {
                if (owner == NULL) {
                    if (type->tag != ArrayRefTag)
                        owner = type;
                }
                else if (permGetFlags(((RefNode *)type)->perm) & MayAlias)
                    return owner;
            }
            else if (owner)
                return owner;
        }
        else if (type->tag == PtrTag && owner)
            return owner;
        place = from;
    }
}

// A call's result handed on as an argument may point into what a unique owner holds,
// reached behind a borrow the call was given ('run(first(a), b)'): each such owner type
// in 'type' is asked. (Into what a shared owner holds, flowGateShapeAsk has asked)
static void flowGateLentThrough(FlowState *fstate, FnCallNode *call, uint32_t i, INode *type, int behind, int depth) {
    type = type ? flowGateTypeDcl(type) : NULL;
    if (type == NULL || depth > 6 || (fstate->gate & FlowGateShape))
        return;
    if (++flowGateVisits > FlowGateTypeVisits) {
        fstate->gate |= FlowGateShape;
        return;
    }
    INode **nodesp;
    uint32_t cnt;
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag: {
        RefNode *ref = (RefNode *)type;
        if (itypeGetTypeDcl(ref->region) == borrowRef)
            behind = 1;
        else if (behind && type->tag != ArrayRefTag && !(permGetFlags(ref->perm) & MayAlias))
            flowGateLentAsk(fstate, call, i, type);
        if (type->tag != VirtRefTag)
            flowGateLentThrough(fstate, call, i, ref->vtexp, behind, depth + 1);
        return;
    }
    case PtrTag:
        flowGateLentThrough(fstate, call, i, ((StarNode *)type)->vtexp, behind, depth + 1);
        return;
    case ArrayTag:
        flowGateLentThrough(fstate, call, i, arrayElemType(type), behind, depth + 1);
        return;
    case TTupleTag:
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp))
            flowGateLentThrough(fstate, call, i, *nodesp, behind, depth + 1);
        return;
    case StructTag: {
        StructNode *st = (StructNode *)type;
        for (nodelistFor(&st->fields, cnt, nodesp))
            flowGateLentThrough(fstate, call, i, ((IExpNode *)*nodesp)->vtype, behind, depth + 1);
        if (st->derived) {
            for (nodesFor(st->derived, cnt, nodesp))
                flowGateLentThrough(fstate, call, i, *nodesp, behind, depth + 1);
        }
        return;
    }
    default:
        return;
    }
}

// What argument 'i' of the call is, or holds, that may lend: a borrow written or an owner
// lent where one is wanted, and the same inside a literal or a call whose value carries it
static void flowGateLends(FlowState *fstate, FnCallNode *call, uint32_t i, INode *node) {
    if (fstate->gate & FlowGateShape)
        return;
    INode **nodesp;
    uint32_t cnt;
    switch (node->tag) {
    case NamedValTag:
        flowGateLends(fstate, call, i, ((NamedValNode *)node)->val);
        return;
    case CastTag:
        if (!flowGateIsOwnedLent((CastNode *)node)) {
            flowGateLends(fstate, call, i, ((CastNode *)node)->exp);
            return;
        }
        break;
    case BorrowTag:
    case ArrayBorrowTag:
        break;
    // '&uni s[i]' on a slice is the index of a borrow of the slice; a field or element
    // of a literal ('(&*o, 1).0', '[&*o][0]') is what that literal was built from
    case ArrIndexTag:
    case FldAccessTag:
        flowGateLends(fstate, call, i, ((FnCallNode *)node)->objfn);
        return;
    case VTupleTag:
        for (nodesFor(((TupleNode *)node)->elems, cnt, nodesp))
            flowGateLends(fstate, call, i, *nodesp);
        return;
    case ArrayLitTag:
        for (nodesFor(((ArrayNode *)node)->elems, cnt, nodesp))
            flowGateLends(fstate, call, i, *nodesp);
        return;
    case TypeLitTag:
    case FnCallTag: {
        FnCallNode *inner = (FnCallNode *)node;
        if (inner->args == NULL || inner->vtype == NULL || flowGateCarriesNone(inner->vtype)
                || !itypeCarriesBorrow(flowGateTypeDcl(inner->vtype)))
            return;
        for (nodesFor(inner->args, cnt, nodesp)) {
            flowGateLends(fstate, call, i, *nodesp);
            if (node->tag == FnCallTag) {
                flowGateVisits = 0;
                flowGateLentThrough(fstate, call, i, ((IExpNode *)*nodesp)->vtype, 0, 0);
            }
        }
        return;
    }
    default:
        return;
    }
    INode *result;
    INode *owner = flowGateLendOwner(node, &result);
    if (owner)
        flowGateLentAsk(fstate, call, i, owner);
    else if (result)
        flowGateLends(fstate, call, i, result);
}

void flowGateLentCall(FlowState *fstate, FnCallNode *call) {
    // (an intrinsic, an init and a '+ ShapeKeeping' call are asked of no borrow)
    if (reshapeCallExempt(call))
        return;
    INode **argsp;
    uint32_t cnt;
    // A borrow beside a closure not marked '+ ShapeKeeping' (a call with more than one argument,
    // one a borrow and another reaching such a closure) is walked: the closure may reshape
    // what the borrow points at, and no variable holds the borrow to ask for the walk
    if (call->args->used > 1) {
        int borrow = 0, closure = 0;
        for (nodesFor(call->args, cnt, argsp)) {
            INode *type = ((IExpNode *)*argsp)->vtype;
            if (type == NULL)
                continue;
            INode *named = flowGateTypeDcl(type);
            if (named->tag == RefTag || named->tag == ArrayRefTag)
                borrow = 1;
            if (!closure && reshapeHandsClosure(named))
                closure = 1;
        }
        if (borrow && closure) {
            fstate->gate |= FlowGateShape;
            return;
        }
    }
    uint32_t i = 0;
    for (nodesFor(call->args, cnt, argsp))
        flowGateLends(fstate, call, i++, *argsp);
}

void flowGateUse(FlowState *fstate, VarDclNode *var) {
    for (uint16_t i = 0; i < fstate->inflightcnt; ++i) {
        if (fstate->inflight[i] == var) {
            fstate->gate |= FlowGateInCall;
            return;
        }
    }
}

void flowGateCount(FlowState *fstate) {
    ++flowGateFns;
    if (fstate->gate)
        ++flowGateGated;
    for (int bit = 0; bit < 7; ++bit) {
        if (fstate->gate & (1 << bit))
            ++flowGateByTrigger[bit];
    }
}

void flowGatePrint() {
    printf("Flow gate: %u of %u functions (holder %u, result %u, store %u, in-call %u, boxed %u, shape %u, static %u)\n\n",
        flowGateGated, flowGateFns, flowGateByTrigger[0], flowGateByTrigger[1],
        flowGateByTrigger[2], flowGateByTrigger[3], flowGateByTrigger[4], flowGateByTrigger[5],
        flowGateByTrigger[6]);
}
