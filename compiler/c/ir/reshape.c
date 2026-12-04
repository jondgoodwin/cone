/** Could a call change the shape of a collection a borrow points into?
 *
 * reshape.h says what is asked. This reads the types for what a value can reach,
 * and a call's arguments for which it is handed; what a function's body does is
 * read by shapeinfer.c (shapeParamReshapes, shapeTypeReshapes).
 *
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "ir.h"

#include <string.h>

// ---- What a type can reach -----------------------------------------------------

#define RcSeenCap 4096
static INode *rcSeen[RcSeenCap];
static uint8_t rcSeenInd[RcSeenCap];
static uint8_t rcOnStack[RcSeenCap];
static int rcN;
static unsigned rcBits;
static INode *rcWant;
static int rcWritable;
static int rcLocalOnly;     // a value lent from a local: an owning virtual reference holds no borrow of one
static int rcMode;          // what the kept answers are kept by: rcWritable and rcLocalOnly
static int rcLow;           // the lowest stack position a struct below reached back to
// Asked about an owner (reshapeReachOwner): rcWant is the struct that holds the collection as a
// field, and this the collection. The collection reached inside any other struct is another
// value than the one the borrow is into, and is not reached; it is reached through a reference
// or pointer that points at it (or at an array of it), which may point at that very one.
// NULL where the collection itself is asked for
static INode *rcDirect;
// Asked of a view into a collection held by value deeper than the lent struct (row 1042): the
// collection and each struct holding it by value between that struct and it (reshapeDirectIntern).
// What reaches the lent struct, or its owner, is asked of the loan of the view's receiver; here
// only a reference or pointer at one of these counts, and the collection or a struct held by
// value in any other struct is another value. rcDirect is then this set's identity (the memo's key)
static INode **rcDirectSet;
// The set the loan being asked carries, and the owner it carries beside it: kept for the one
// call, death or hook asked of that loan, so no analysis of a callee's body meets it
static INode **rcActiveSet;
static INode *rcActiveOwner;
static INode **rcPendingSet;
// The argument's own type: its permission says what the callee may do with it, and the
// writable borrows it holds are the ones that can be copied out of it
static INode *rcRoot;

// What one struct reaches, kept: asked of nearly every call made while a borrow is
// held, and the same types come round. Kept only where the answer was settled
// without leaning on a struct still being walked above it
typedef struct {
    INode *st;
    INode *want;
    INode *direct;
    uint8_t writable;
    uint8_t ind;
    uint8_t bits;
    uint8_t used;
} RcMemo;

static RcMemo *rcMemo = NULL;
static uint32_t rcMemoCap = 0;
static uint32_t rcMemoUsed = 0;

static uint32_t rcMemoHash(INode *st, INode *want, INode *direct, int writable, int ind) {
    uint64_t h = ((uint64_t)(uintptr_t)st * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)(uintptr_t)want * 0xC2B2AE3D27D4EB4Full)
        ^ ((uint64_t)(uintptr_t)direct * 0xD6E8FEB86659FD93ull) ^ ((uint64_t)writable << 3) ^ ((uint64_t)ind << 5);
    return (uint32_t)(h >> 32);
}

static RcMemo *rcMemoFind(INode *st, INode *want, int writable, int ind) {
    if (rcMemoCap == 0)
        return NULL;
    uint32_t at = rcMemoHash(st, want, rcDirect, writable, ind) & (rcMemoCap - 1);
    while (rcMemo[at].used) {
        if (rcMemo[at].st == st && rcMemo[at].want == want && rcMemo[at].direct == rcDirect
                && rcMemo[at].writable == writable && rcMemo[at].ind == ind)
            return &rcMemo[at];
        at = (at + 1) & (rcMemoCap - 1);
    }
    return NULL;
}

static void rcMemoPut(INode *st, INode *want, int writable, int ind, unsigned bits) {
    if ((rcMemoUsed + 1) * 2 > rcMemoCap) {
        RcMemo *old = rcMemo;
        uint32_t oldcap = rcMemoCap;
        rcMemoCap = oldcap ? oldcap * 2 : 1024;
        rcMemo = (RcMemo *)memAllocBlk(rcMemoCap * sizeof(RcMemo));
        memset(rcMemo, 0, rcMemoCap * sizeof(RcMemo));
        for (uint32_t i = 0; i < oldcap; ++i) {
            if (!old[i].used)
                continue;
            uint32_t at = rcMemoHash(old[i].st, old[i].want, old[i].direct, old[i].writable, old[i].ind) & (rcMemoCap - 1);
            while (rcMemo[at].used)
                at = (at + 1) & (rcMemoCap - 1);
            rcMemo[at] = old[i];
        }
    }
    uint32_t at = rcMemoHash(st, want, rcDirect, writable, ind) & (rcMemoCap - 1);
    while (rcMemo[at].used)
        at = (at + 1) & (rcMemoCap - 1);
    rcMemo[at].st = st;
    rcMemo[at].want = want;
    rcMemo[at].direct = rcDirect;
    rcMemo[at].writable = (uint8_t)writable;
    rcMemo[at].ind = (uint8_t)ind;
    rcMemo[at].bits = (uint8_t)bits;
    rcMemo[at].used = 1;
    ++rcMemoUsed;
}

// A trait that is no enum: what a virtual reference points at, a container whose type is not
// known (a borrow into the value behind '&<mut Trait', tied to the receiver by a method's result)
static int rcIsVirtualCont(INode *type) {
    return type && type->tag == StructTag && (type->flags & TraitType) && !reshapeIsSum(type);
}

// The trait of an erased closure ('fn()', 'fn(x: i32) i32'): the one a value's closure is called through
static int rcIsClosureTrait(INode *type) {
    INode *t = itypeGetTypeDcl(type);
    return t && t->tag == StructTag && (t->flags & TraitType) && ((StructNode *)t)->callsig != NULL;
}

// The bit a reference to an erased closure adds (row 1207): ReachClosure, unless the reference is
// marked '+ Sendable'. A value made 'Uni[fn() + Sendable]' (or '&<fn() + Sendable') was held, where it
// was made, to what Sendable asks of every capture (refMarksUnmet, fnSigMarkRefusal): no 'Rc', no
// 'Arc[mut]' or other owner a thread may not hold without a race-safe permission, no borrow, no raw
// pointer. So it holds no shared 'mut' owner to store over what a view lent beside it points into.
// What Sendable lets a capture hold that writes (an 'Arc[Mutex, T]') is reached only by taking the
// lock, which the borrow lent beside the closure holds, so a closure that takes it blocks and frees
// nothing. (Only this bit is narrowed: the rows 1066 and 1205 walks still see the virtual reference)
static unsigned rcClosureBit(RefNode *ref) {
    return !(ref->marks & RefMarkSendable) && rcIsClosureTrait(ref->vtexp) ? ReachClosure : 0;
}

// Asked about an owner: does a reference or pointer point at the collection itself, or at an
// array of it? Such a reference may point at the very value the borrow is into, whatever struct
// holds it. A reference to a struct that holds one as a field does not, unless that struct is the
// owner (rcWant), which the walk meets on its own.
static int rcPointsAtDirect(INode *pointee) {
    if (rcDirect == NULL || pointee == NULL)
        return 0;
    INode *t = itypeGetTypeDcl(pointee);
    if (t && t->tag == ArrayTag)
        t = itypeGetTypeDcl(arrayElemType(t));
    if (rcDirectSet) {
        for (INode **m = rcDirectSet; *m; ++m) {
            if (*m == t)
                return 1;
        }
        return 0;
    }
    return t == rcDirect;
}

// What the walk found, with the way it came there ('ind'). Under a '&imm' view only
// what is past a shared 'mut' owner counts: the view promises nothing of that value
static void rcFound(unsigned bits, int ind) {
    if ((ind & 16) && !(ind & 8))
        return;
    rcBits |= bits | ((ind & 8) ? ReachSharedOwner : 0);
}

// The collection reached through a reference, as the walk reaches a struct it wants
static void rcReachDirect(int ind) {
    if (!(ind & 2))
        rcFound(ReachBorrowed | ((ind & 4) ? 0 : ReachOwned), ind);
}

// 'ind': bit 0, a reference or pointer has been passed through on the way; bit 1, the walk is
// under a read-only view, through which nothing is written but by a reference beneath it
// that is itself shared mutable or a writable borrow; bit 2, a reference that does not own
// what it points at (a borrow, a raw pointer) has been passed through; bit 3, a shared
// 'mut' owner ('Rc[mut]') or a writable borrow held within what was handed over ('& &mut
// List', a struct or tuple holding a '&mut') has been passed through, which can be copied
// out and written through however read-only the way to it was; bit 4, a '&imm' view has
// been passed through
static void rcWalk(INode *type, int ind) {
    if (type == NULL)
        return;
    switch (type->tag) {
    case NameUseTag:
        if (isTypeNode(type))
            rcWalk(itypeGetTypeDcl(type), ind);
        return;
    case AliasDclTag:
        rcWalk(((AliasDclNode *)type)->target, ind);
        return;
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        // The owner itself is what is wanted (reshapeOwnerCont): reached as a struct is
        if ((type->tag == RefTag || type->tag == VirtRefTag) && rcWant && type->tag == rcWant->tag
                && itypeIsSame(type, rcWant)) {
            if (!(ind & 2))
                rcFound((ind & 1) ? (ReachBorrowed | ((ind & 4) ? 0 : ReachOwned)) : ReachContained, ind);
            // Under a read-only view, what it owns may hold another that can be written
            if (!(ind & 2) || type->tag == VirtRefTag)
                return;
        }
        INode *perm = ref->perm == unknownType ? (INode *)roPerm : itypeGetTypeDcl(ref->perm);
        uint16_t pflags = perm && perm->tag == PermTag ? permWriterFlags(perm) : 0;
        // An owning reference ('Uni', 'Rc', 'Arc', a user region) keeps what it points at alive:
        // the walk stays 'owned' through it (ReachOwned); a borrow does not
        int owning = ref->region && itypeGetTypeDcl(ref->region) != borrowRef;
        int sharedown = owning && (pflags & MayAliasWrite);
        // A writable borrow that is not the argument itself, but held by what is handed over.
        // Not a '&uni': it moves, so a read-only view of it gives no copy to write through
        int heldwriter = !owning && (pflags & MayWrite) && perm != (INode *)uniPerm && type != rcRoot;
        // A read-only reference cannot write what it reaches, however many others may; but
        // a writable borrow it reaches (a field of a struct it points at: 'Guard' holding a
        // '&mut List') can be copied out and written through, and is followed. So is a shared
        // 'mut' owner, which can be copied out of what a read-only or '&imm' view reaches
        if (rcWritable && ref->region && !owning && (perm == (INode *)immPerm || perm == (INode *)roPerm)) {
            // Followed: what it points at may hold a '&mut' ('& &mut Ed', a closure's capture
            // of a '&mut' parameter), which still reaches a writable path
            if (type->tag != VirtRefTag)
                rcWalk(ref->vtexp, 1 | 2 | (ind & (8 | 16 | 32)) | (type != rcRoot ? 32 : 0) | (perm == (INode *)immPerm ? 16 : 0));
            // A read-only reference to an erased closure not marked '+ ShapeKeeping' runs code that
            // is not known, which may hold an 'Rc[mut]' and write through it, whatever the
            // read-only way to it (row 1066): reached as past a shared 'mut' owner. Another trait's
            // read-only reference stays unasked (Error.report's 'self.toText' must compile)
            else if (!(ref->marks & RefMarkShapeKeeping) && rcIsClosureTrait(ref->vtexp))
                rcFound(ReachVirtual | ReachBorrowed | rcClosureBit(ref), ind | 8);
            return;
        }
        if (type->tag == VirtRefTag) {
            // Held as a field (Bug 30): a call through a reference marked '+ ShapeKeeping' reshapes
            // nothing the caller reaches by a shared mutable path (held where the value became the
            // reference, shapeKeepsVia), so it reaches nothing here. An unmarked one could be anything
            if (ref->marks & RefMarkShapeKeeping)
                return;
            // An owning virtual reference holds only global borrows (it names no lifetime), so
            // it cannot reach a local of this function
            if (rcLocalOnly && owning)
                return;
            rcFound(ReachVirtual | ReachBorrowed | rcClosureBit(ref),
                ind | (sharedown || heldwriter ? 8 : 0));
            return;
        }
        // A 'mut' reference or a writable borrow beneath a read-only view can be written through
        int nind = 1 | (owning ? (ind & 4) : 4)
            | ((ind & 2) && !(pflags & MayAliasWrite) && !heldwriter ? 2 : 0)
            | (ind & (8 | 16 | 32)) | (type != rcRoot ? 32 : 0) | (sharedown || heldwriter ? 8 : 0);
        if (!(nind & 2) && rcPointsAtDirect(ref->vtexp)) {
            rcReachDirect(nind);
            return;
        }
        rcWalk(ref->vtexp, nind);
        return;
    }
    case PtrTag:
        if (!(ind & 2) && rcPointsAtDirect(((StarNode *)type)->vtexp)) {
            rcReachDirect(1 | 4 | (ind & (2 | 8 | 16)));
            return;
        }
        rcWalk(((StarNode *)type)->vtexp, 1 | 4 | 32 | (ind & (2 | 8 | 16)));
        return;
    case ArrayTag:
        rcWalk(arrayElemType(type), ind);
        return;
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp))
            rcWalk(*nodesp, ind);
        return;
    }
    case StructTag:
    {
        // A borrow into what a virtual reference points at (a trait is the container): a value
        // of any type that complies with the trait may be that value
        if (type == rcWant || (rcIsVirtualCont(rcWant)
                && !(((StructNode *)type)->flags & TraitType) && structDeclaresTraitTree((StructNode *)type, (StructNode *)rcWant, 0))) {
            // Under a read-only view it is reached and not written, but a shared 'mut' owner it
            // holds may lead to another that is ('next: Rc[mut, Node]'): its fields are walked
            if (!(ind & 2)) {
                rcFound((ind & 1) ? (ReachBorrowed | ((ind & 4) ? 0 : ReachOwned)) : ReachContained, ind);
                return;
            }
        }
        RcMemo *kept = rcMemoFind(type, rcWant, rcMode, ind);
        if (kept) {
            rcBits |= kept->bits;
            return;
        }
        for (int i = 0; i < rcN; ++i) {
            if (rcSeen[i] == type && rcSeenInd[i] == ind) {
                // On the stack: its walk is not done, so what is above it leans on it.
                // Done but not kept: what it reached was cut short by one that was
                if (rcOnStack[i]) {
                    if (i < rcLow)
                        rcLow = i;
                }
                else
                    rcLow = 0;
                return;
            }
        }
        if (rcN >= RcSeenCap) {
            rcBits |= ReachGaveUp | ReachBorrowed | ReachSharedOwner;
            rcLow = 0;
            return;
        }
        int at = rcN++;
        rcSeen[at] = type;
        rcSeenInd[at] = (uint8_t)ind;
        rcOnStack[at] = 1;
        unsigned outer = rcBits;
        int outerLow = rcLow;
        rcBits = 0;
        rcLow = RcSeenCap;
        INode **nodesp;
        uint32_t cnt;
        // Inner mode: a raw pointer field of a shape-changing struct held by value (bit 5 clear:
        // no reference or pointer between the argument and it) is that struct's own block of
        // elements, another value than the set's members, so it does not count as a pointer at
        // one. Unconstrained pointers are 'trust's domain. No other kind of pointer is excused.
        int ownblock = rcDirectSet && !(ind & 32) && shapeChanging((StructNode *)type);
        for (nodelistFor(&((StructNode *)type)->fields, cnt, nodesp)) {
            INode *ftype = ((IExpNode *)*nodesp)->vtype;
            INode *fdcl = ownblock ? itypeGetTypeDcl(ftype) : NULL;
            if (fdcl && fdcl->tag == PtrTag)
                rcWalk(((StarNode *)fdcl)->vtexp, 1 | 4 | 32 | (ind & (2 | 8 | 16)));
            else
                rcWalk(ftype, ind);
        }
        if (((StructNode *)type)->derived) {
            for (nodesFor(((StructNode *)type)->derived, cnt, nodesp))
                rcWalk(*nodesp, ind);
        }
        rcOnStack[at] = 0;
        // Settled when nothing it walked leans on a struct above it
        if (rcLow >= at && (type->flags & TypeChecked))
            rcMemoPut(type, rcWant, rcMode, ind, rcBits);
        rcBits |= outer;
        rcLow = rcLow < outerLow ? rcLow : outerLow;
        return;
    }
    default:
        return;
    }
}

// 'owner' (or NULL): the struct that holds the collection 'cont' as a field, where a borrow
// into the collection was taken through that field. The value the borrow is into is then
// reached by reaching the owner, or by a reference that points at a collection of that
// type; the same type held as a field of any other struct is another value (rcDirect)
static unsigned reshapeReachOwnerMode(INode *type, INode *cont, INode *owner, int writable, int local) {
    rcN = 0;
    rcBits = 0;
    rcLow = RcSeenCap;
    rcWant = owner ? owner : cont;
    rcDirect = owner ? cont : NULL;
    rcDirectSet = NULL;
    if (rcActiveSet && cont == rcActiveSet[0] && owner == rcActiveOwner) {
        rcWant = NULL;
        rcDirectSet = rcActiveSet;
        rcDirect = (INode *)rcActiveSet;
    }
    rcWritable = writable;
    rcLocalOnly = local;
    rcMode = (writable ? 1 : 0) | (local ? 2 : 0);
    rcRoot = type ? itypeGetTypeDcl(type) : NULL;
    rcWalk(type, 0);
    rcDirect = NULL;
    rcDirectSet = NULL;
    return rcBits;
}

static unsigned reshapeReachMode(INode *type, INode *cont, int writable, int local) {
    INode **outer = rcActiveSet;
    rcActiveSet = NULL;
    unsigned bits = reshapeReachOwnerMode(type, cont, NULL, writable, local);
    rcActiveSet = outer;
    return bits;
}

// The sets are kept for good, one of each, so a set's address is its identity (the memo's key)
INode **reshapeDirectIntern(INode **members, int n) {
    static INode ***kept = NULL;
    static int nkept = 0, capkept = 0;
    for (int k = 0; k < nkept; ++k) {
        int i = 0;
        while (i < n && kept[k][i] == members[i])
            ++i;
        if (i == n && kept[k][n] == NULL)
            return kept[k];
    }
    if (nkept == capkept) {
        capkept = capkept ? capkept * 2 : 16;
        kept = (INode ***)realloc(kept, capkept * sizeof(INode **));
    }
    INode **set = (INode **)malloc((n + 1) * sizeof(INode *));
    memcpy(set, members, n * sizeof(INode *));
    set[n] = NULL;
    kept[nkept++] = set;
    return set;
}

// Set by the loan walk just before it asks reshapeCall, reshapeDeath or reshapeHook of a loan
// that carries a set; taken by that one ask
void reshapeDirectPending(INode **set) {
    rcPendingSet = set;
}

// An ask made of the loan with 'set' (or none) and 'owner': what it reaches is walked in that mode,
// and nowhere beneath it
#define RcAskWith(owner, call) \
    INode **outerSet = rcActiveSet; \
    INode *outerOwner = rcActiveOwner; \
    rcActiveSet = rcPendingSet; \
    rcActiveOwner = (owner); \
    rcPendingSet = NULL; \
    int answer = (call); \
    rcActiveSet = outerSet; \
    rcActiveOwner = outerOwner; \
    return answer;

unsigned reshapeReach(INode *type, INode *cont, int writable) {
    return reshapeReachMode(type, cont, writable, 0);
}

int reshapeHandsClosure(INode *type) {
    return (reshapeReachMode(type, NULL, 1, 0) & ReachClosure) != 0;
}

// ---- Globals -----------------------------------------------------------------------

static VarDclNode **rgGlobals = NULL;
static uint32_t rgUsed = 0;
static uint32_t rgCap = 0;
// While a body made later is checked, the globals it may ask about: those noted
// when its type's member check passed it by (reshapeGlobalLimit)
static uint32_t rgLimit = UINT32_MAX;
#define rgSeen() (rgUsed < rgLimit ? rgUsed : rgLimit)

uint32_t reshapeGlobalLimit(uint32_t limit) {
    uint32_t outer = rgLimit;
    rgLimit = limit;
    return outer;
}

// The type of a 'var' global that does not exist: a library's body asked, for the record its include
// file keeps (shapeHoldRecord), as if the caller had handed it a reference to such a global
static INode *rgHypo = NULL;

INode *reshapeHypoGlobal(INode *type) {
    INode *outer = rgHypo;
    rgHypo = type;
    return outer;
}

// While on, every type counts as reached by a global (an include file's record of a body that runs
// code it cannot see: shapeHoldRecord). Returns the previous setting
static int rgHypoAny = 0;

int reshapeHypoAny(int on) {
    int outer = rgHypoAny;
    rgHypoAny = on;
    return outer;
}

// The globals under way: typed, their note still to come (a layout nests)
#define RgUnderWayCap 32
static VarDclNode *rgUnderWay[RgUnderWayCap];
static uint32_t rgUnderWayUsed = 0;

void reshapeGlobalUnderWay(VarDclNode *var) {
    // Deeper than this, one is noted at once, which only asks more of a call
    if (rgUnderWayUsed == RgUnderWayCap)
        reshapeNoteGlobal(var);
    else
        rgUnderWay[rgUnderWayUsed++] = var;
}

void reshapeNoteUnderWay(void) {
    while (rgUnderWayUsed > 0)
        reshapeNoteGlobal(rgUnderWay[--rgUnderWayUsed]);
}

void reshapeNoteGlobal(VarDclNode *var) {
    for (uint32_t i = 0; i < rgUnderWayUsed; ++i) {
        if (rgUnderWay[i] == var) {
            rgUnderWay[i] = rgUnderWay[--rgUnderWayUsed];
            break;
        }
    }
    // (noted early, by reshapeNoteUnderWay)
    for (uint32_t i = rgUsed; i > 0; --i) {
        if (rgGlobals[i - 1] == var)
            return;
    }
    if (rgUsed == rgCap) {
        VarDclNode **old = rgGlobals;
        rgCap = rgCap ? rgCap * 2 : 64;
        rgGlobals = (VarDclNode **)memAllocBlk(rgCap * sizeof(VarDclNode *));
        if (old)
            memcpy(rgGlobals, old, rgUsed * sizeof(VarDclNode *));
    }
    rgGlobals[rgUsed++] = var;
}

// Per collection type: how many globals were looked at, and whether one reaches it
typedef struct {
    INode *cont;
    uint32_t looked;
    uint8_t reaches;
} RgMemo;
#define RgMemoCap 8
static RgMemo rgMemo[RgMemoCap];
static uint32_t rgMemoUsed = 0;
static uint32_t rgMemoNext = 0;

// Does one of the first 'count' globals reach 'cont'? ('writable': a 'var' one.)
// What the memos below keep is of every global, so a limited asking is not theirs
static int rgReachAmong(INode *cont, int writable, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        VarDclNode *var = rgGlobals[i];
        if (writable && var->perm && !(permGetFlags(var->perm) & MayWrite))
            continue;
        INode *type = var->vtype;
        if (type == NULL || type == unknownType || reshapeReach(type, cont, 0))
            return 1;
    }
    return 0;
}

int reshapeGlobalsReach(INode *cont) {
    // A key an include file records ('@reshapes') is the importer's knowledge of a global it cannot
    // see, so a type a library reshapes through its globals counts as reached by a global. Asked
    // before the memo: keys are added as include files parse, and the memo knows only this compile's
    if (shapeRecordKeyKnown(cont))
        return 1;
    if (rgHypoAny || (rgHypo && reshapeReach(rgHypo, cont, 0)))
        return 1;
    if (rgSeen() < rgUsed)
        return rgReachAmong(cont, 0, rgSeen());
    RgMemo *m = NULL;
    for (uint32_t i = 0; i < rgMemoUsed; ++i) {
        if (rgMemo[i].cont == cont)
            m = &rgMemo[i];
    }
    if (m == NULL) {
        m = &rgMemo[rgMemoNext];
        rgMemoNext = (rgMemoNext + 1) % RgMemoCap;
        if (rgMemoUsed < RgMemoCap)
            ++rgMemoUsed;
        m->cont = cont;
        m->looked = 0;
        m->reaches = 0;
    }
    for (; m->looked < rgUsed && !m->reaches; ++m->looked) {
        INode *type = rgGlobals[m->looked]->vtype;
        // A type not worked out yet could be anything
        if (type == NULL || type == unknownType || reshapeReach(type, cont, 0))
            m->reaches = 1;
    }
    return m->reaches;
}

// The same, of the globals that can be written ('var' ones): a 'let' global cannot change under a borrow
static RgMemo rgMutMemo[RgMemoCap];
static uint32_t rgMutMemoUsed = 0;
static uint32_t rgMutMemoNext = 0;

int reshapeMutGlobalsReach(INode *cont) {
    if (rgHypoAny || (rgHypo && reshapeReach(rgHypo, cont, 0)))
        return 1;
    if (rgSeen() < rgUsed)
        return rgReachAmong(cont, 1, rgSeen());
    RgMemo *m = NULL;
    for (uint32_t i = 0; i < rgMutMemoUsed; ++i) {
        if (rgMutMemo[i].cont == cont)
            m = &rgMutMemo[i];
    }
    if (m == NULL) {
        m = &rgMutMemo[rgMutMemoNext];
        rgMutMemoNext = (rgMutMemoNext + 1) % RgMemoCap;
        if (rgMutMemoUsed < RgMemoCap)
            ++rgMutMemoUsed;
        m->cont = cont;
        m->looked = 0;
        m->reaches = 0;
    }
    for (; m->looked < rgUsed && !m->reaches; ++m->looked) {
        VarDclNode *var = rgGlobals[m->looked];
        if (var->perm && !(permGetFlags(var->perm) & MayWrite))
            continue;
        INode *type = var->vtype;
        // A type not worked out yet could be anything: taken as reaching, but not kept
        if (type == NULL || type == unknownType)
            return 1;
        if (reshapeReach(type, cont, 0))
            m->reaches = 1;
    }
    return m->reaches;
}

// ---- The types a global reaches ----------------------------------------------------

// Each type a call might be asked about, as the container of a borrow, that some global reaches: a
// shape-changing struct, an enum, a trait, or an owner's type (reshapeOwnerCont), found by
// following the global's type through fields, elements, references, pointers and type arguments.
// What a library's include file records of a function (shapeReshapeRecord) is asked of each
static INode **rgConts = NULL;
static uint32_t rgContsUsed = 0;
static uint32_t rgContsCap = 0;
static INode **rgSeenTypes = NULL;
static uint32_t rgSeenUsed = 0;
static uint32_t rgSeenCap = 0;

static int rgPush(INode ***list, uint32_t *used, uint32_t *cap, INode *node) {
    for (uint32_t i = 0; i < *used; ++i) {
        if ((*list)[i] == node)
            return 0;
    }
    if (*used == *cap) {
        INode **old = *list;
        *cap = *cap ? *cap * 2 : 64;
        *list = (INode **)memAllocBlk(*cap * sizeof(INode *));
        if (old)
            memcpy(*list, old, *used * sizeof(INode *));
    }
    (*list)[(*used)++] = node;
    return 1;
}

static void rgContWalk(INode *type) {
    if (type == NULL)
        return;
    switch (type->tag) {
    case NameUseTag:
        if (isTypeNode(type))
            rgContWalk(itypeGetTypeDcl(type));
        return;
    case AliasDclTag:
        rgContWalk(((AliasDclNode *)type)->target);
        return;
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        if (type->tag == RefTag && ref->region && itypeGetTypeDcl(ref->region) != borrowRef)
            rgPush(&rgConts, &rgContsUsed, &rgContsCap, reshapeOwnerCont(type));
        rgContWalk(ref->vtexp);
        return;
    }
    case PtrTag:
        rgContWalk(((StarNode *)type)->vtexp);
        return;
    case ArrayTag:
        rgContWalk(arrayElemType(type));
        return;
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp))
            rgContWalk(*nodesp);
        return;
    }
    case StructTag:
    {
        if (!rgPush(&rgSeenTypes, &rgSeenUsed, &rgSeenCap, type))
            return;
        if (((StructNode *)type)->genericinfo)
            return;
        if (shapeChanging((StructNode *)type) || reshapeIsSum(type) || (type->flags & TraitType))
            rgPush(&rgConts, &rgContsUsed, &rgContsCap, type);
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&((StructNode *)type)->fields, cnt, nodesp))
            rgContWalk(((IExpNode *)*nodesp)->vtype);
        Nodes *args = itypeInstanceTypeArgs(type);
        if (args) {
            for (nodesFor(args, cnt, nodesp))
                rgContWalk(*nodesp);
        }
        return;
    }
    default:
        return;
    }
}

uint32_t reshapeGlobalConts(INode ***conts) {
    rgContsUsed = 0;
    rgSeenUsed = 0;
    for (uint32_t i = 0; i < rgUsed; ++i) {
        if (rgGlobals[i]->vtype != NULL && rgGlobals[i]->vtype != unknownType)
            rgContWalk(rgGlobals[i]->vtype);
    }
    *conts = rgConts;
    return rgContsUsed;
}

uint32_t reshapeGlobalCount(void) {
    return rgSeen();
}

VarDclNode *reshapeGlobalAt(uint32_t i) {
    return i < rgSeen() ? rgGlobals[i] : NULL;
}

// ---- Values the function owns whole ---------------------------------------------

INode *reshapeUnborrow(INode *e) {
    while (e->tag == DerefTag) {
        INode *ref = ((StarNode *)e)->vtexp;
        while (ref->tag == CastTag && !(ref->flags & FlagConvert))
            ref = ((CastNode *)ref)->exp;
        if (ref->tag != BorrowTag)
            break;
        e = ((RefNode *)ref)->vtexp;
    }
    return e;
}

// The local a place is of, when it is one this function owns whole, else NULL
static VarDclNode *reshapeLocalRoot(INode *e, INode *cont) {
    for (;;) {
        e = reshapeUnborrow(e);
        if (e->tag == CastTag && !(e->flags & FlagConvert))
            e = ((CastNode *)e)->exp;
        else if (e->tag == FldAccessTag)
            e = ((FnCallNode *)e)->objfn;
        else if (e->tag == ArrIndexTag && iexpGetTypeDcl(((FnCallNode *)e)->objfn)->tag == ArrayTag)
            e = ((FnCallNode *)e)->objfn;
        else
            break;
    }
    VarDclNode *var = siNamedVar(e);
    if (!var || var->scope == 0 || (var->flags & FlagStatic))
        return NULL;
    INode *t = iexpGetTypeDcl(e);
    // A local holding an owning reference is the owner's own place, when the container asked of
    // is an owner: no other name reaches it but a borrow of it (the loan's own, 'mine' below)
    if (reshapeIsOwner(cont) && (t->tag == RefTag || t->tag == VirtRefTag) && ((RefNode *)t)->region
            && itypeGetTypeDcl(((RefNode *)t)->region) != borrowRef)
        return var;
    return t->tag != RefTag && t->tag != ArrayRefTag && t->tag != VirtRefTag && t->tag != PtrTag ? var : NULL;
}

int reshapeUniqueLocalOf(INode *e, INode *cont) {
    return reshapeLocalRoot(e, cont) != NULL;
}

int reshapeUniqueLocal(INode *e) {
    return reshapeLocalRoot(e, NULL) != NULL;
}

// The same, but not one of the locals 'mine' (n of them): a local a loan points into has
// other names, the loan's own borrow among them
static int reshapeUniqueLocalExcept(INode *e, VarDclNode **mine, int n, INode *cont) {
    VarDclNode *var = reshapeLocalRoot(e, cont);
    for (int i = 0; var && i < n; ++i) {
        if (mine[i] == var)
            return 0;
    }
    return var != NULL;
}

// ---- A store ---------------------------------------------------------------------

int reshapeIsSum(INode *type) {
    return type && type->tag == StructTag && (type->flags & TraitType) && (type->flags & (HasTagField | SameSize));
}

// Is this place an element of a collection of type 'cont': reached by indexing one
// ('m[0]', '&mut m[i].name', 'self.items[k]'), a call of one of its methods that hands
// out a reference to what it holds, and field steps and dereferences from there?
static int reshapeElementOf(INode *e, INode *cont) {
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
            e = ((StarNode *)e)->vtexp;
            continue;
        case FldAccessTag:
            e = ((FnCallNode *)e)->objfn;
            continue;
        case ArrIndexTag:
            e = ((FnCallNode *)e)->objfn;
            continue;
        case FnCallTag:
        {
            FnCallNode *call = (FnCallNode *)e;
            if (call->args == NULL || call->args->used == 0)
                return 0;
            INode *recv = nodesGet(call->args, 0);
            INode *rt = iexpGetTypeDcl(recv);
            if (rt->tag == RefTag && itypeGetTypeDcl(((RefNode *)rt)->vtexp) == cont)
                return 1;
            e = recv;
            continue;
        }
        default:
            return 0;
        }
    }
}

// ---- An owner as the container ----------------------------------------------------

int reshapeIsOwner(INode *cont) {
    return cont && (cont->tag == RefTag || cont->tag == VirtRefTag);
}

// A borrow into what an owning reference ('Uni', 'Rc', 'Arc', a program's region) points at
// is a borrow into a value the owner frees when it is stored over, as a list is when its
// block is replaced. The owner's type stands for it, one node for all the types that are
// the same (the inference keeps its answers by the node)
static INode **roConts = NULL;
static uint32_t roUsed = 0;
static uint32_t roCap = 0;

INode *reshapeOwnerCont(INode *ownertype) {
    for (uint32_t i = 0; i < roUsed; ++i) {
        if (roConts[i] == ownertype || itypeIsSame(roConts[i], ownertype))
            return roConts[i];
    }
    if (roUsed == roCap) {
        INode **old = roConts;
        roCap = roCap ? roCap * 2 : 64;
        roConts = (INode **)memAllocBlk(roCap * sizeof(INode *));
        if (old)
            memcpy(roConts, old, roUsed * sizeof(INode *));
    }
    roConts[roUsed++] = ownertype;
    return ownertype;
}

// Can a value of 'type' reach a 'cont' by a way that leaves what it owns uniquely: through
// anything but its own fields, elements, variants and unique ('Uni') references? 'seen' (n of
// them) is the structs walked; too many are taken as reaching
static int reshapeWayBack(INode *type, INode *cont, INode **seen, int *n) {
    type = type ? itypeGetTypeDcl(type) : NULL;
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case RefTag:
    {
        RefNode *ref = (RefNode *)type;
        if (ref->region && regionIsMove(itypeGetTypeDcl(ref->region)))
            return reshapeWayBack(ref->vtexp, cont, seen, n);
        return reshapeReach(type, cont, 1) != 0;
    }
    case ArrayRefTag:
    case VirtRefTag:
    case PtrTag:
        return reshapeReach(type, cont, 1) != 0;
    case ArrayTag:
        return reshapeWayBack(arrayElemType(type), cont, seen, n);
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (reshapeWayBack(*nodesp, cont, seen, n))
                return 1;
        }
        return 0;
    }
    case StructTag:
    {
        for (int i = 0; i < *n; ++i) {
            if (seen[i] == type)
                return 0;
        }
        if (*n >= 64)
            return 1;
        seen[(*n)++] = type;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&((StructNode *)type)->fields, cnt, nodesp)) {
            if (reshapeWayBack(((IExpNode *)*nodesp)->vtype, cont, seen, n))
                return 1;
        }
        if (((StructNode *)type)->derived) {
            for (nodesFor(((StructNode *)type)->derived, cnt, nodesp)) {
                if (reshapeWayBack(*nodesp, cont, seen, n))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

int reshapeOwnerAbove(INode *cont, INode *recvtype) {
    if (cont->tag != RefTag || !((RefNode *)cont)->region
            || !regionIsMove(itypeGetTypeDcl(((RefNode *)cont)->region)))
        return 0;
    INode *self = itypeGetTypeDcl(recvtype);
    if (self == NULL || self->tag != RefTag)
        return 0;
    INode *seen[64];
    int n = 0;
    return !reshapeWayBack(((RefNode *)self)->vtexp, cont, seen, &n);
}

int reshapeStoreHits(INode *lval, INode *cont) {
    INode *stored = iexpGetTypeDcl(lval);
    if (stored != NULL && reshapeIsOwner(cont)) {
        // The owner replaced whole, or a value holding it by value or through owners alone
        return ((stored->tag == RefTag || stored->tag == VirtRefTag) && itypeIsSame(stored, cont))
            || ((stored->tag == StructTag || stored->tag == ArrayTag || stored->tag == TTupleTag
                || ((stored->tag == RefTag || stored->tag == VirtRefTag) && ((RefNode *)stored)->region
                    && itypeGetTypeDcl(((RefNode *)stored)->region) != borrowRef))
                && (reshapeReach(stored, cont, 0) & (ReachContained | ReachOwned)) != 0);
    }
    if (stored == NULL || stored == cont)
        return stored != NULL;
    if (stored->tag != StructTag && stored->tag != ArrayTag && stored->tag != TTupleTag
            && !((stored->tag == RefTag || stored->tag == ArrayRefTag) && ((RefNode *)stored)->region
                && itypeGetTypeDcl(((RefNode *)stored)->region) != borrowRef))
        return 0;
    // A value holding the other by value, or through owning references alone ('Uni', 'Rc',
    // 'Arc'): replaced whole, it takes the old one with it (the last owner's going frees it)
    if (reshapeReach(stored, cont, 0) & (ReachContained | ReachOwned))
        return 1;
    // An element that owns something (a String), replaced inside a collection: what the
    // old one owned is freed
    return !reshapeIsSum(cont) && stored->tag == StructTag && itypeNeedsFinal(stored)
        && reshapeReach(cont, stored, 0) != 0 && reshapeElementOf(lval, cont);
}

// ---- A call ----------------------------------------------------------------------

// What the callee may write through its parameter k: that parameter's own
// permission, which is what it was declared to need, not the argument's
static INode *reshapeParmType(FnDclNode *callee, uint32_t k, INode *arg) {
    if (callee && callee->vtype && callee->vtype->tag == FnSigTag && k < ((FnSigNode *)callee->vtype)->parms->used)
        return iexpGetTypeDcl(nodesGet(((FnSigNode *)callee->vtype)->parms, k));
    return iexpGetTypeDcl(arg);
}

// The function a call names, when it names one
static FnDclNode *reshapeCallee(FnCallNode *call) {
    INode *fnn = call->objfn;
    return isNameUseNode(fnn) && ((NameUseNode *)fnn)->dclnode && ((NameUseNode *)fnn)->dclnode->tag == FnDclTag
        ? (FnDclNode *)((NameUseNode *)fnn)->dclnode : NULL;
}

// A call no borrow is asked of: an intrinsic acts on the memory it is handed and reshapes no
// collection, an init builds a value that has no other name yet, and a call through a virtual
// reference marked '+ ShapeKeeping' is one the caller's borrows survive: the value behind it was
// held to reshape nothing it reaches through a shared mutable path where it became the reference
// (shapeKeepsVia)
static int reshapeExempt(FnCallNode *call, FnDclNode *callee) {
    return (callee && ((callee->dclinfo.facts & DclIntrinsic) || (callee->value && callee->value->tag == IntrinsicTag)
            || fnDclIsInit(callee)))
        || shapeKeepingCall(call);
}

int reshapeCallExempt(FnCallNode *call) {
    return reshapeExempt(call, reshapeCallee(call));
}

// A value this function owns whole, lent to a call while a borrow into what a caller lent is
// held: does it reach a 'cont' that is not its own storage? Its fields, elements and variants,
// what it owns uniquely (through a region that declares 'Move', as 'Uni' does) and a collection's
// own block are its own, and no borrow of the caller's points into them. A borrow, a shared
// owner, a virtual reference or a raw pointer leads out, and what it reaches is asked as any
// argument is. A collection's own block is what a raw pointer field of a type that changes shape
// points at; its pointer to its region (core's 'MemRegion') is a raw pointer like any other.
// That a collection's pointer leads only into its own block is not checked: that is 'trust's to
// promise. 'seen' (n of them) is the structs walked; too many are taken as reaching
#define BeyondSeenCap 256
static int reshapeBeyondOwn(INode *type, INode *cont, INode *owner, int local, INode **seen, int *n) {
    type = type ? itypeGetTypeDcl(type) : NULL;
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
    {
        RefNode *ref = (RefNode *)type;
        if (ref->region && regionIsMove(itypeGetTypeDcl(ref->region)))
            return reshapeBeyondOwn(ref->vtexp, cont, owner, local, seen, n);
        break;
    }
    case VirtRefTag:
    case PtrTag:
        break;
    case ArrayTag:
        return reshapeBeyondOwn(arrayElemType(type), cont, owner, local, seen, n);
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (reshapeBeyondOwn(*nodesp, cont, owner, local, seen, n))
                return 1;
        }
        return 0;
    }
    case StructTag:
    {
        for (int i = 0; i < *n; ++i) {
            if (seen[i] == type)
                return 0;
        }
        if (*n >= BeyondSeenCap)
            return 1;
        seen[(*n)++] = type;
        StructNode *st = (StructNode *)type;
        int collection = shapeCollection(st);
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&st->fields, cnt, nodesp)) {
            INode *ftype = ((IExpNode *)*nodesp)->vtype;
            INode *fdcl = collection ? itypeGetTypeDcl(ftype) : NULL;
            if (fdcl && fdcl->tag == PtrTag && !coreIsRegion(itypeGetTypeDcl(((StarNode *)fdcl)->vtexp)))
                ftype = ((StarNode *)fdcl)->vtexp;
            if (reshapeBeyondOwn(ftype, cont, owner, local, seen, n))
                return 1;
        }
        if (st->derived) {
            for (nodesFor(st->derived, cnt, nodesp)) {
                if (reshapeBeyondOwn(*nodesp, cont, owner, local, seen, n))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
    return (reshapeReachOwnerMode(type, cont, owner, 1, local) & (ReachBorrowed | ReachVirtual)) != 0;
}

static int reshapeArgArenaDeath(INode *at, INode *cont, INode *owner, int local);

static int reshapeCallBody(FnCallNode *call, FnDclNode *meth, int recvunique, INode *cont, INode *owner,
        INode *recvowner, ReshapeVerdict *verdict, VarDclNode **mine, int nmine, int skiprecv, const CallNotes *notes) {
    FnDclNode *callee = reshapeCallee(call);
    verdict->why = ReshapeNot;
    verdict->callee = callee;
    if (reshapeExempt(call, callee))
        return 0;
    uint32_t nargs = call->args ? call->args->used : 0;
    int visible = !(call->flags & FlagVDisp) && siVisible(callee);
    // 'skiprecv': the borrow is the receiver's own (an owner lent to its method as 'self'), which is
    // the value the method works on and no other name for the owner
    uint32_t first = skiprecv && nargs > 0 ? 1 : 0;

    // A call handed nothing it could write through (a read-only reference, a number)
    // can reshape only through a global: most calls, dismissed at once. What reaches the
    // collection past a shared 'mut' owner is written through however it was handed over
    int capable = 0;
    for (uint32_t k = first; k < nargs && !capable; ++k) {
        INode *t = iexpGetTypeDcl(nodesGet(call->args, k));
        // A read-only reference to a value holding borrows can write through a 'var' one it holds
        INode *pointee = nmine > 0 && (t->tag == RefTag || t->tag == ArrayRefTag) ? itypeGetTypeDcl(((RefNode *)t)->vtexp) : NULL;
        capable = ((t->tag == RefTag || t->tag == ArrayRefTag) && (permGetFlags(((RefNode *)t)->perm) & MayWrite))
            || (pointee && pointee->tag == StructTag && ((StructNode *)pointee)->carriesborrow != CarriesBorrowNo)
            || (t->tag == StructTag && ((StructNode *)t)->carriesborrow != CarriesBorrowNo)
            || t->tag == PtrTag || t->tag == VirtRefTag
            || (reshapeReachOwnerMode(t, cont, owner, 1, nmine > 0) & ReachSharedOwner)
            // An arena handed by value may die in the callee (row 1171)
            || reshapeArgArenaDeath(t, cont, owner, nmine > 0);
    }
    if (!capable) {
        // Through a global: of the body when visible; of the include file's record ('@reshapes') when
        // it leaves the body out, whose library globals are not visible here
        if ((visible && reshapeGlobalsReach(cont) && shapeTypeReshapes(callee, cont, 0))
                || shapeRecordReshapes(callee, cont)) {
            verdict->why = ReshapeGlobal;
            return 1;
        }
        return 0;
    }

    // The receiver, a method on the collection itself: layer 2 reads its body
    // (layer 1, assuming a method it cannot read reshapes), and a read-only
    // 'self' or a receiver nothing else reaches is no danger
    if (nargs > 0 && meth) {
        INode *t0 = iexpGetTypeDcl(nodesGet(call->args, 0));
        if (t0->tag == RefTag && itypeGetTypeDcl(((RefNode *)t0)->vtexp) == cont) {
            // Asked here, and not again below; but a read-only one that holds a shared 'mut'
            // owner of another is asked below of that too
            if (!(reshapeReachOwnerMode(t0, cont, owner, 1, nmine > 0) & ReachSharedOwner))
                first = 1;
            INode *selft = iexpGetTypeDcl(nodesGet(((FnSigNode *)meth->vtype)->parms, 0));
            int writes = selft->tag == RefTag && (permGetFlags(((RefNode *)selft)->perm) & MayWrite) != 0;
            // The receiver is a field of one struct, the borrow is into a field of another (or an
            // element of a list that is no field of the receiver's struct): two values, whatever
            // paths reach the structs. The borrow's value is the receiver only if it is the same
            // struct's field (or a name or call result, which says nothing of where it is held)
            if (owner && recvowner && owner != recvowner && !itypeIsSame(owner, recvowner))
                writes = 0;
            // The view is held by nothing but this receiver reference ('stack[top].next()': the
            // '&mut' the element index handed back, whose view of the element nothing else holds,
            // pwOwnHolder): the method works on the very value the view is of, and no other name
            // for it is held across the call (row 1042)
            if (notes && (notes->arg[0] & ArgHeldOwn))
                writes = 0;
            if (writes && !recvunique && !visible) {
                verdict->why = ReshapeReceiverUnseen;
                return 1;
            }
            if (writes && !recvunique && shapeParamReshapes(callee, 0)) {
                verdict->why = ReshapeReceiver;
                return 1;
            }
        }
    }

    // The receiver is a field of the container itself, held by value ('r.buf.append(..)' while a
    // borrow into 'r.buf's storage is held, taken by a method of 'r' through a reference that
    // reborrows it): a method that reshapes the field reshapes the container's own storage, the
    // very value the borrow is into, through another name than the one the borrow was taken by
    if (nargs > 0 && meth && recvowner && cont->tag == StructTag
            && (recvowner == cont || itypeIsSame(recvowner, cont)
                // the container is the trait a virtual reference names: the field's owner is a type declaring it
                || (rcIsVirtualCont(cont) && recvowner->tag == StructTag && !(recvowner->flags & TraitType)
                    && structDeclaresTraitTree((StructNode *)recvowner, (StructNode *)cont, 0)))) {
        INode *t0 = iexpGetTypeDcl(nodesGet(call->args, 0));
        if (t0->tag == RefTag && itypeGetTypeDcl(((RefNode *)t0)->vtexp) != cont) {
            INode *selft = iexpGetTypeDcl(nodesGet(((FnSigNode *)meth->vtype)->parms, 0));
            int writes = selft->tag == RefTag && (permGetFlags(((RefNode *)selft)->perm) & MayWrite) != 0;
            if (writes && !recvunique && !visible) {
                verdict->why = ReshapeReceiverUnseen;
                return 1;
            }
            if (writes && !recvunique && shapeParamReshapes(callee, 0)) {
                verdict->why = ReshapeReceiver;
                return 1;
            }
        }
    }

    // The other arguments: any that can reach the collection by a path the callee
    // may write by. A value this function owns whole (a local lent or handed
    // over) is not the shared one, but what it holds by reference still may be.
    int writable = 0;
    for (uint32_t k = first; k < nargs; ++k) {
        unsigned note = notes && k < CallNoteArgs ? notes->arg[k] : 0;
        if (note & (ArgUnreached | ArgPlaceApart | ArgHeldOwn | ArgUniqueRef))
            continue;
        INode *arg = nodesGet(call->args, k);
        INode *at = iexpGetTypeDcl(arg);
        // A value owning an arena, handed by value: the callee owns the arena and may drop it, which runs
        // the 'final' of every type recorded as allocated into an arena, that no field of the value
        // shows. If the death of those reaches the container, the call may reshape it as the callee's
        // own summary says (row 1171: shapeTypeReshapes below reads the by-value parameter's death)
        if (reshapeArgArenaDeath(at, cont, owner, nmine > 0)) {
            writable = 1;
            continue;
        }
        // An argument handed by value (moved or copied in) whose by-value closure holds no reference,
        // pointer (but a shape-changing struct's own block), virtual reference or open trait is the
        // callee's own storage: a container the caller has lent cannot be it (moving a lent value is
        // refused), and it reaches nothing else the callee could write the container through
        if (at->tag != RefTag && at->tag != ArrayRefTag && at->tag != VirtRefTag && at->tag != PtrTag
                && pwIsOwnedValue(at))
            continue;
        // A read-only erased closure handed beside a borrow that points only into locals, by a path through
        // no shared 'mut' owner: what a closure may hold ('Rc[mut]', a 'Cell') reaches no local that no such
        // owner holds, and a '&mut' it holds cannot be written through a read-only closure (Error 1397), so
        // it has no way to store over what the borrow is into ('apply(x => c.s, 1)' with a view 'c' into a
        // local enum). Row 1066's reach is for a borrow some shared owner holds. A closure called directly
        // as the receiver is asked as before
        if (notes && notes->localview && at->tag == VirtRefTag && rcIsClosureTrait(((RefNode *)at)->vtexp)
                && !(k == 0 && (call->flags & FlagVDisp))
                && (((RefNode *)at)->perm == unknownType || itypeGetTypeDcl(((RefNode *)at)->perm) == (INode *)roPerm
                    || itypeGetTypeDcl(((RefNode *)at)->perm) == (INode *)immPerm))
            continue;
        INode *ba = arg;
        while (ba->tag == CastTag && !(ba->flags & FlagConvert))
            ba = ((CastNode *)ba)->exp;
        INode *wt = reshapeParmType(callee, k, arg);
        // A virtual call's receiver ('&<mut Trait', a '&<mut fn' called) hides the type behind
        // it, and the trait method's declared 'self: &mut Trait' names no fields: the call is
        // asked of the virtual reference it was made through, which may reach any container
        if (k == 0 && (call->flags & FlagVDisp) && at->tag == VirtRefTag && wt->tag == RefTag
                && (permGetFlags(((RefNode *)wt)->perm) & MayWrite))
            wt = at;
        // A closure called directly, whatever its 'self' (the call's receiver, read-only too): it may
        // hold an 'Rc[mut]' and write through it, so it reaches a borrow whose own path passes through a
        // shared 'mut' owner (row 1205; rule (a) of rcWalk, for a closure value called here and not
        // reached through a callee's parameter). Not asked of a borrow reached by no shared owner
        // ('visit(xs: &List, f: &<fn(x: &T))' iterating a plain list), nor one marked '+ ShapeKeeping'
        else if (k == 0 && (call->flags & FlagVDisp) && at->tag == VirtRefTag && notes && notes->sharedpath
                && !(((RefNode *)at)->marks & RefMarkShapeKeeping) && rcIsClosureTrait(((RefNode *)at)->vtexp))
            wt = at;
        // A borrow of a field of the container itself, lent for the callee to write through its
        // parameter ('put(&mut r.items, ..)' while a borrow into 'r' is held): the callee reaches the
        // container's own storage through a collection it holds, which no type of the parameter says,
        // so it is asked as a method called on that field is (the receiver block above)
        if ((ba->tag == BorrowTag || ba->tag == ArrayBorrowTag) && (at->tag == RefTag || at->tag == ArrayRefTag)
                && (wt->tag == RefTag || wt->tag == ArrayRefTag)
                && (permGetFlags(((RefNode *)wt)->perm) & MayWrite) && cont->tag == StructTag
                && !(note & ArgApart)
                && !reshapeUniqueLocalExcept(((RefNode *)ba)->vtexp, mine, nmine, cont)) {
            INode *fo = pwReceiverFieldOwner(ba, 0);
            if (fo && (fo == cont || itypeIsSame(fo, cont))) {
                if (!visible) {
                    verdict->why = ReshapeUnseen;
                    return 1;
                }
                if (shapeParamReshapes(callee, k)) {
                    verdict->why = ReshapeBody;
                    return 1;
                }
            }
        }
        unsigned bits;
        // A local lent whole: written '&mut local', or held by the reference handed (ArgHeldAlone)
        int whole = at->tag == RefTag && ((note & ArgHeldAlone)
            || (ba->tag == BorrowTag && reshapeUniqueLocalExcept(((RefNode *)ba)->vtexp, mine, nmine, cont)));
        if (whole || (ba->tag == BorrowTag && at->tag == RefTag && (note & ArgApart))) {
            // The callee may write what the borrow lends only if its parameter says so: a
            // read-only one, through what the local holds by a 'mut' reference, or by a shared
            // 'mut' owner, which a '&imm' one reaches too
            INode *wp = wt->tag == RefTag ? (((RefNode *)wt)->perm == unknownType ? (INode *)roPerm
                : itypeGetTypeDcl(((RefNode *)wt)->perm)) : NULL;
            if (wp == (INode *)immPerm || wp == (INode *)roPerm) {
                bits = reshapeReachOwnerMode(wt, cont, owner, 1, nmine > 0);
                if (!(bits & ReachSharedOwner) && (wp == (INode *)immPerm || nmine == 0))
                    bits = 0;
                bits &= ReachBorrowed | ReachVirtual;
            }
            // A borrow into what a caller lent points into no storage of this function's own
            else if (whole && notes && notes->calleronly) {
                INode *seen[BeyondSeenCap];
                int n = 0;
                bits = reshapeBeyondOwn(((RefNode *)at)->vtexp, cont, owner, nmine > 0, seen, &n) ? ReachBorrowed : 0;
            }
            else
                bits = reshapeReachOwnerMode(((RefNode *)at)->vtexp, cont, owner, 1, nmine > 0) & (ReachBorrowed | ReachVirtual);
        }
        else if (at->tag != RefTag && at->tag != ArrayRefTag && at->tag != VirtRefTag && at->tag != PtrTag)
            bits = reshapeReachOwnerMode(wt, cont, owner, 1, nmine > 0) & (ReachBorrowed | ReachVirtual);
        else
            bits = reshapeReachOwnerMode(wt, cont, owner, 1, nmine > 0);
        if (bits)
            writable = 1;
    }
    if (writable) {
        // A trait as the container (the value behind a virtual reference): which type it is,
        // and so what a body reshapes of it, is not known here
        if (!visible || rcIsVirtualCont(cont)) {
            verdict->why = ReshapeUnseen;
            return 1;
        }
        if (shapeTypeReshapes(callee, cont, 1)) {
            verdict->why = ReshapeBody;
            return 1;
        }
        return 0;
    }
    // Handed nothing that reaches it: only a callee that does so through a global (its body's, when
    // visible; else its include file's record)
    if ((visible && reshapeGlobalsReach(cont) && shapeTypeReshapes(callee, cont, 0))
            || shapeRecordReshapes(callee, cont)) {
        verdict->why = ReshapeGlobal;
        return 1;
    }
    return 0;
}

// ---- A death ---------------------------------------------------------------------

int reshapeDeathReaches(INode *self, INode *cont, INode *owner, int local) {
    INode *seen[BeyondSeenCap];
    int n = 0;
    return reshapeBeyondOwn(self, cont, owner, local, seen, &n);
}

typedef struct {
    INode *cont;
    INode *owner;
    int local;
    int globalview;
    int hook;       // a region's hook: handed no value of the caller's, so asked of globals alone
    ReshapeVerdict *verdict;
} ReshapeDying;

// Would a call of 'fn' handed the dying 'self' reshape the collection, as reshapeCallBody asks:
// through what the value reaches beyond its own storage, or else through a global
static int reshapeDeathChanges(ShapeDeath *death, ReshapeDying *d) {
    FnDclNode *fn = death->final;
    // An owning virtual reference holds only global borrows, and a shared 'mut' owner or a
    // global it names may be anything: as a mutable virtual call is asked
    if (death->kind == DeathVirtual)
        return (reshapeReachOwnerMode(death->self, d->cont, d->owner, 1, d->local) & (ReachBorrowed | ReachVirtual)) != 0;
    // A generator's frame is walked as the locals it holds (shapeEachDeath)
    if (death->kind == DeathFrame)
        return 0;
    if (reshapeDeathReaches(death->self, d->cont, d->owner, d->local))
        return !siVisible(fn) || rcIsVirtualCont(d->cont) || shapeTypeReshapes(fn, d->cont, 1);
    return (siVisible(fn) && reshapeGlobalsReach(d->cont) && shapeTypeReshapes(fn, d->cont, 0))
        || shapeRecordReshapes(fn, d->cont);
}

// One piece of code a death runs, asked as a written call of it would be, with the
// dying value as what it is handed
static int reshapeDeathAsk(ShapeDeath *death, void *vd) {
    ReshapeDying *d = (ReshapeDying *)vd;
    FnDclNode *fn = death->final;
    // An arena's death before the types it may hold are all known: the walk is made again
    if (death->kind == DeathUnsettled) {
        ++shapeUnsettled;
        return 0;
    }
    if (!d->hook && reshapeDeathChanges(death, d)) {
        d->verdict->why = ReshapeDeath;
        d->verdict->callee = fn;
        return 1;
    }
    if (!d->globalview)
        return 0;
    // As reshapeCallWritesGlobal asks a written call: code the type does not show may
    // write anything
    if (death->kind == DeathFinal && !((fn->flags & FlagExtern) ? shapeExternReachesCallable(death->self)
            : !siVisible(fn) || shapeTypeWritesGlobal(fn, d->cont)))
        return 0;
    d->verdict->why = d->globalview == 2 ? ReshapeDeathGlobalMaybe : ReshapeDeathGlobal;
    d->verdict->callee = fn;
    return 1;
}

// A value handed to a call by value which owns an arena: the call is where the arena may die, and
// its death runs the 'final' of types no field of the value shows. Asked as a death is (the same
// walk, reshapeDeathAsk), not through the call's own summary: that is asked next, of the callee, and
// says whether the parameter dies there. A reference, a pointer or a value with no arena in it is
// the ordinary question
static int reshapeArgArenaDeath(INode *at, INode *cont, INode *owner, int local) {
    if (at == NULL || at == unknownType || at->tag == RefTag || at->tag == ArrayRefTag || at->tag == VirtRefTag
            || at->tag == PtrTag || !shapeOwnsArena(at))
        return 0;
    ReshapeVerdict verdict;
    verdict.why = ReshapeNot;
    verdict.callee = NULL;
    ReshapeDying dying = { cont, owner, local, 0, 0, &verdict };
    return shapeEachDeath(at, reshapeDeathAsk, &dying);
}

int reshapeDeath(INode *type, INode *cont, INode *owner, int local, int globalview, ReshapeVerdict *verdict) {
    ReshapeDying dying = { cont, owner, local, globalview, 0, verdict };
    verdict->why = ReshapeNot;
    verdict->callee = NULL;
    RcAskWith(owner, shapeEachDeath(type, reshapeDeathAsk, &dying))
}

int reshapeDeathOne(ShapeDeath *death, INode *cont, INode *owner, int local, int globalview, ReshapeVerdict *verdict) {
    ReshapeDying dying = { cont, owner, local, globalview, 0, verdict };
    verdict->why = ReshapeNot;
    verdict->callee = NULL;
    return reshapeDeathAsk(death, &dying);
}

int reshapeDeathOwn(ShapeDeath *death) {
    return death->kind == DeathFinal && (!siVisible(death->final) || shapeParamReshapes(death->final, 0));
}

int reshapeHook(INode *reftype, int copy, INode *cont, int globalview, ReshapeVerdict *verdict) {
    ReshapeDying dying = { cont, NULL, 0, globalview, 1, verdict };
    verdict->why = ReshapeNot;
    verdict->callee = NULL;
    RcAskWith(NULL, shapeEachHook(reftype, copy, reshapeDeathAsk, &dying))
}

// Asked of a call made while a borrow into a 'var' global is held: may it store over a value of
// 'cont' through a global (shapeTypeWritesGlobal)? Code that could be anything may: a virtual
// call, a function value, a Cone function whose body is not here, an 'extern' C function handed
// something that can reach anything callable (a '&fn', a virtual reference, a closure an owner
// holds) that it may call back. Any other 'extern' is asked as any call is, of what it is handed
// (the ordinary check). No summary is made of which global a function writes
int reshapeCallWritesGlobal(FnCallNode *call, INode *cont) {
    FnDclNode *callee = reshapeCallee(call);
    if (reshapeExempt(call, callee))
        return 0;
    return (call->flags & FlagVDisp) || callee == NULL || shapeExternHandsCallable(call, callee)
        || (!(callee->flags & FlagExtern) && (!siVisible(callee) || shapeTypeWritesGlobal(callee, cont)));
}

// The same for a call handed a borrow of a global of another module (flowGateGlobalHanded): the
// callee's own body was checked against its signature, so only what it does by name or through code
// it cannot see counts (shapeTypeWritesGlobalByName)
int reshapeCallWritesGlobalByName(FnCallNode *call, INode *cont) {
    FnDclNode *callee = reshapeCallee(call);
    if (reshapeExempt(call, callee))
        return 0;
    return (call->flags & FlagVDisp) || callee == NULL || shapeExternHandsCallable(call, callee)
        || (!(callee->flags & FlagExtern) && (!siVisible(callee) || shapeTypeWritesGlobalByName(callee, cont)));
}

int reshapeCall(FnCallNode *call, FnDclNode *meth, int recvunique, INode *cont, INode *owner, INode *recvowner,
        int globalview, ReshapeVerdict *verdict, VarDclNode **mine, int nmine, int skiprecv, const CallNotes *notes) {
    INode **outerSet = rcActiveSet;
    INode *outerOwner = rcActiveOwner;
    rcActiveSet = rcPendingSet;
    rcActiveOwner = owner;
    rcPendingSet = NULL;
    int answer = 0;
    if (reshapeCallBody(call, meth, recvunique, cont, owner, recvowner, verdict, mine, nmine, skiprecv, notes))
        answer = 1;
    // The borrow points into a 'var' global, or into something reached from one: a call that may
    // reshape the container's type through a global does, by the inference that judges every call
    else if (globalview && reshapeCallWritesGlobal(call, cont)) {
        verdict->why = globalview == 2 ? ReshapeGlobalMaybe : ReshapeGlobalView;
        answer = 1;
    }
    rcActiveSet = outerSet;
    rcActiveOwner = outerOwner;
    return answer;
}
