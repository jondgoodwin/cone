/** The path walk: flow state along each path, with joins
 * @file
 *
 * flowpath.h says what it is for. The state is one mutable current state plus
 * an undo log: a fork remembers the log's position; an arm's end pops the log
 * back to it, keeping what the arm changed as its delta; a join sets each fact
 * any arm changed to the union over the arms, an arm that did not change it
 * contributing its value at the fork. So a fork costs nothing and a join costs
 * what the arms changed, not the size of the state.
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "ir.h"

#include <assert.h>
#include <memory.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

// *********************
// Sets of ids
// *********************

static PathSet *pathSetNew(uint32_t cnt) {
    PathSet *set = (PathSet *)memAllocBlk(sizeof(PathSet) + cnt * sizeof(uint32_t));
    set->cnt = cnt;
    return set;
}

int pathSetHas(PathSet *set, uint32_t id) {
    if (set == NULL)
        return 0;
    uint32_t lo = 0;
    uint32_t hi = set->cnt;
    while (lo < hi) {
        uint32_t mid = (lo + hi) >> 1;
        if (set->ids[mid] == id)
            return 1;
        if (set->ids[mid] < id)
            lo = mid + 1;
        else
            hi = mid;
    }
    return 0;
}

PathSet *pathSetAdd(PathSet *set, uint32_t id) {
    if (pathSetHas(set, id))
        return set;
    uint32_t cnt = set ? set->cnt : 0;
    PathSet *added = pathSetNew(cnt + 1);
    uint32_t i = 0;
    uint32_t k = 0;
    while (i < cnt && set->ids[i] < id)
        added->ids[k++] = set->ids[i++];
    added->ids[k++] = id;
    while (i < cnt)
        added->ids[k++] = set->ids[i++];
    return added;
}

// The set without 'id'
static PathSet *pathSetWithout(PathSet *set, uint32_t id) {
    if (!pathSetHas(set, id))
        return set;
    if (set->cnt == 1)
        return NULL;
    PathSet *less = pathSetNew(set->cnt - 1);
    uint32_t k = 0;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if (set->ids[i] != id)
            less->ids[k++] = set->ids[i];
    }
    return less;
}

// The loans of 'set' but for those of a place reached through the variable
// 'var', by its name (loanNamesThrough). Storing over the whole of 'var' makes
// such a loan stale: the name now says another place, as in 'cur = next(cur)',
// whose borrow of '*cur' is of the old one, so the new 'cur' does not hold it.
static PathSet *pathSetWithoutThrough(PathSet *set, uint32_t var) {
    if (set == NULL)
        return set;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if (!loanNamesThrough(loanOf(set->ids[i]), var))
            ++kept;
    }
    if (kept == set->cnt)
        return set;
    if (kept == 0)
        return NULL;
    PathSet *less = pathSetNew(kept);
    uint32_t k = 0;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if (!loanNamesThrough(loanOf(set->ids[i]), var))
            less->ids[k++] = set->ids[i];
    }
    return less;
}

// Is every id of 'a' in 'b'?
static int pathSetWithin(PathSet *a, PathSet *b) {
    if (a == NULL || a == b)
        return 1;
    if (b == NULL)
        return 0;
    uint32_t k = 0;
    for (uint32_t i = 0; i < a->cnt; ++i) {
        while (k < b->cnt && b->ids[k] < a->ids[i])
            ++k;
        if (k == b->cnt || b->ids[k] != a->ids[i])
            return 0;
    }
    return 1;
}

PathSet *pathSetUnion(PathSet *a, PathSet *b) {
    if (pathSetWithin(b, a))
        return a;
    if (pathSetWithin(a, b))
        return b;
    PathSet *both = pathSetNew(a->cnt + b->cnt);
    uint32_t i = 0, k = 0, n = 0;
    while (i < a->cnt && k < b->cnt) {
        if (a->ids[i] < b->ids[k])
            both->ids[n++] = a->ids[i++];
        else if (a->ids[i] > b->ids[k])
            both->ids[n++] = b->ids[k++];
        else {
            both->ids[n++] = a->ids[i++];
            ++k;
        }
    }
    while (i < a->cnt)
        both->ids[n++] = a->ids[i++];
    while (k < b->cnt)
        both->ids[n++] = b->ids[k++];
    both->cnt = n;
    return both;
}

static int pathSetEqual(PathSet *a, PathSet *b) {
    return pathSetWithin(a, b) && pathSetWithin(b, a);
}

// Does a loan set hold an entry with a slot's tag (flowloan.h)? Entries sort
// by their bits: untagged near ones below LoanIdMask, tagged near ones up to
// LoanFar, and the far ones after, untagged first.
static int pathSetTagged(PathSet *set) {
    if (set == NULL || set->cnt == 0)
        return 0;
    if (set->ids[set->cnt - 1] > (LoanFar | LoanIdMask))
        return 1;
    uint32_t lo = 0;
    uint32_t hi = set->cnt;
    while (lo < hi) {
        uint32_t mid = (lo + hi) >> 1;
        if (set->ids[mid] <= LoanIdMask)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < set->cnt && set->ids[lo] < LoanFar;
}

int pathSetHasLoan(PathSet *set, uint32_t loan) {
    if (set == NULL)
        return 0;
    if (pathSetHas(set, loan) || pathSetHas(set, loan | LoanFar))
        return 1;
    if (!pathSetTagged(set))
        return 0;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if (loanOf(set->ids[i]) == loan)
            return 1;
    }
    return 0;
}

// What a remade loan set does with each entry: the entry it becomes, or
// PathDrop to leave it out
#define PathDrop UINT32_MAX
enum PathRemake {
    RemakeNear,         // made near
    RemakeFar,          // made far
    RemakeUntagged,     // its tag dropped
    RemakeTagged,       // tagged 'tag'
    RemakeSlots,        // kept only with no tag or a tag among 'mask''s slots
    RemakePointees,     // what a reference's argument points at holds: a far loan, with no tag or
                        // a tag among 'mask''s slots, made near; a near one, the place the
                        // reference points at itself, left out
    RemakeBlind,        // made blind (LoanBlind): a near one where 'mask' has CapBlindNear, a far
                        // one where it has CapBlindFar
    RemakeSighted,      // the blind ones left out
};

static uint32_t pathRemakeEntry(uint32_t e, int how, uint32_t tag, uint32_t mask) {
    switch (how) {
    case RemakeNear:
        return e & ~LoanFar;
    case RemakeFar:
        return e | LoanFar;
    case RemakeUntagged:
        return e & ~LoanTagMask;
    case RemakeTagged:
        return (e & ~LoanTagMask) | (tag << LoanTagShift);
    case RemakeSlots:
        return loanTag(e) == 0 || (mask & (1u << (loanTag(e) - 1))) ? e : PathDrop;
    case RemakeBlind:
        return mask & ((e & LoanFar) ? CapBlindFar : CapBlindNear) ? e | LoanBlind : e;
    case RemakeSighted:
        return e & LoanBlind ? PathDrop : e;
    default:    // RemakePointees
        if (!(e & LoanFar) || (loanTag(e) && !(mask & (1u << (loanTag(e) - 1)))))
            return PathDrop;
        return e & ~(LoanFar | LoanTagMask);
    }
}

// A loan set with each entry remade 'how' (PathRemake); the set itself where
// nothing changes. The entries are few, so they are put back in order by
// insertion.
static PathSet *pathSetRemake(PathSet *set, int how, uint32_t tag, uint32_t mask) {
    if (set == NULL)
        return set;
    uint32_t i;
    for (i = 0; i < set->cnt; ++i) {
        if (pathRemakeEntry(set->ids[i], how, tag, mask) != set->ids[i])
            break;
    }
    if (i == set->cnt)
        return set;
    PathSet *made = pathSetNew(set->cnt);
    uint32_t n = 0;
    for (i = 0; i < set->cnt; ++i) {
        uint32_t e = pathRemakeEntry(set->ids[i], how, tag, mask);
        if (e == PathDrop)
            continue;
        uint32_t k = n;
        while (k > 0 && made->ids[k - 1] > e)
            --k;
        if (k > 0 && made->ids[k - 1] == e)
            continue;
        memmove(&made->ids[k + 1], &made->ids[k], (n - k) * sizeof(uint32_t));
        made->ids[k] = e;
        ++n;
    }
    if (n == 0)
        return NULL;
    made->cnt = n;
    return made;
}

// A loan set with every loan made far ('far'), or near. With no tag among
// them, the far ones sort after the near, each run in order, so the two runs
// are merged; a tagged set is remade.
static PathSet *pathSetLoansAs(PathSet *set, int far) {
    if (set == NULL)
        return set;
    if (pathSetTagged(set))
        return pathSetRemake(set, far ? RemakeFar : RemakeNear, 0, 0);
    uint32_t nnear = 0;
    while (nnear < set->cnt && !(set->ids[nnear] & LoanFar))
        ++nnear;
    if (nnear == (far ? 0 : set->cnt))
        return set;
    PathSet *as = pathSetNew(set->cnt);
    uint32_t bit = far ? LoanFar : 0;
    uint32_t i = 0, k = nnear, n = 0;
    while (i < nnear || k < set->cnt) {
        uint32_t a = i < nnear ? set->ids[i] : UINT32_MAX;
        uint32_t b = k < set->cnt ? loanOf(set->ids[k]) : UINT32_MAX;
        if (a <= b) {
            ++i;
            if (a == b)
                ++k;
        }
        else
            ++k;
        as->ids[n++] = (a <= b ? a : b) | bit;
    }
    as->cnt = n;
    return as;
}

// A loan set with no tag: what a value carries once it leaves the struct the
// tags are of
static PathSet *pathSetUntagged(PathSet *set) {
    return pathSetTagged(set) ? pathSetRemake(set, RemakeUntagged, 0, 0) : set;
}

// A loan set with every loan both near and far: what a value carries where
// which of its loans its borrows point at, and which are held further on, is
// not known (a call's result, what a call may store)
static PathSet *pathSetUnsure(PathSet *set) {
    if (set == NULL)
        return set;
    PathSet *near = pathSetLoansAs(set, 0);
    return pathSetUnion(near, pathSetLoansAs(near, 1));
}

// What a value read through a reference holding 'set' carries, or a borrow of
// something further on through a reference that may alias does: no loan only
// near, which is of the place the reference points at itself and so holds
// the value rather than being held by it; and each far one, as a loan the
// value may point at or hold further on. The far ones sort after the near,
// each run in order, so the result is the far run stripped, then the far run.
static PathSet *pathSetThrough(PathSet *set) {
    if (set == NULL)
        return set;
    uint32_t k = 0;
    while (k < set->cnt && !(set->ids[k] & LoanFar))
        ++k;
    uint32_t nfar = set->cnt - k;
    if (nfar == 0)
        return NULL;
    PathSet *made = pathSetNew(2 * nfar);
    for (uint32_t i = 0; i < nfar; ++i) {
        made->ids[i] = set->ids[k + i] & ~LoanFar;
        made->ids[nfar + i] = set->ids[k + i];
    }
    return made;
}

// A loan set with only the loans held in 'slots' of the struct its tags are
// of, and those with no tag
static PathSet *pathSetSlots(PathSet *set, uint32_t slots) {
    return slots == LifeAllSlots || !pathSetTagged(set) ? set : pathSetRemake(set, RemakeSlots, 0, slots);
}

// *********************
// The walk's state
// *********************

// A fact as it was (the undo log), or as an arm left it (a delta)
typedef struct {
    uint32_t var;
    PathSet *holds;
    PathSet *pending;
    uint32_t hmask;
    uint8_t state;
} PathEntry;

// What one path changed since a mark, and the value it hands its target
typedef struct PathDelta {
    struct PathDelta *next;
    PathSet *value;
    uint32_t cnt;
    PathEntry ents[];
} PathDelta;

// A block being walked: where it started, and what jumped to it
typedef struct {
    BlockNode *blk;
    uint32_t declstart;     // its first variable on the declared-variable stack
    uint32_t mark;          // the log's position at its start (a loop: at its head)
    PathDelta *exits;       // each 'break' leaving it
    PathDelta *loops;       // each 'continue' to it, and its body's end (a loop)
    int dropped;            // a 'try' block whose value a statement discards
} PathFrame;

PathVar *pathVars = NULL;
static uint32_t nvars = 0;
static uint32_t varcap = 0;

static PathEntry *pathLog = NULL;
static uint32_t nlog = 0;
static uint32_t logcap = 0;

// The variables declared by the blocks being walked, innermost last
static uint32_t *decls = NULL;
static uint32_t ndecls = 0;
static uint32_t declcap = 0;

// The stand-ins of the temporaries the statements being walked made, newest last
static uint32_t *temps = NULL;
static uint32_t ntemps = 0;
static uint32_t tempcap = 0;
// Releases due when a statement's temporaries die, in their places among them (pwTempDies)
typedef struct {
    INode *site;
    INode *type;
    PathSet *holds;
} PwDyingTemp;
static int pwKeepsOld = 0;      // storing for ':=', which releases nothing
static PwDyingTemp *dyings = NULL;
static uint32_t ndyings = 0;
static uint32_t dyingcap = 0;

// The stand-ins of the function's dereferences of a borrow that is no place
// (pwYieldStandIn), by the reference dereferenced
typedef struct {
    INode *ref;
    VarDclNode *var;
} PwYield;
static PwYield *yields = NULL;
static uint32_t nyields = 0;
static uint32_t yieldcap = 0;

static PathFrame *frames = NULL;
static uint32_t nframes = 0;
static uint32_t framecap = 0;

// The variables a join is gathering
static uint32_t *touched = NULL;
static uint32_t touchedcap = 0;

static uint32_t stamp = 0;
static int dead = 0;            // the current path has jumped away: nothing after it runs
static int pathLoans = 1;       // borrow freezing is walking
static int pathDrops = 0;       // drop flags are walking
static int pathGpuChoices = 0;  // a reference chosen at run time is refused: a GPU target's loan walk
static PathSet *pwRetFirst = NULL;  // on a GPU target, what the first 'return' walked carries
static int pwRetSeen = 0;
static FnDclNode *pwCurFn = NULL;   // the function being walked

FnDclNode *flowPathCurrentFn(void) { return pwCurFn; }

// Where a lock's guard gives its lock back: a point after a statement, or at
// the start of a block, with no use of the guard's borrow after it on any path
// (pwLockPoint). Each is a candidate until a use of a holder of the borrow
// fires its live mark (flowloan.h, loanLockLive); at the walk's end the
// candidates never fired are made statements of their blocks (pwLockApply)
typedef struct {
    BlockNode *blk;
    INode *site;        // the statement it follows, or the block itself for its start
    VarDclNode *guard;
    uint32_t mark;      // its live mark
    uint8_t start;      // the start of the block
} LockPoint;

static LockPoint *lockpts = NULL;
static uint32_t nlockpts = 0;
static uint32_t lockptcap = 0;
static int pwSawGuard = 0;      // a lock's guard has been declared in this function
static int pwQuiet = 0;         // inside a block whose statements give no lock back early
static int pwArm = 0;           // the block about to be walked is an arm of an 'if'
static BlockNode *pwDroppedTry = NULL; // the 'try' block about to be walked, its value discarded

// -V 2 tallies
static uint32_t statFns = 0;
static uint32_t statLoanFns = 0;
static uint32_t statLoops = 0;
static uint32_t statRewalks = 0;
static uint32_t statMostWalks = 0;

// A loop is walked until the facts at its head stop changing; the walk that
// finds nothing new is its last. A loop that would need more than this many
// walks is refused (pwLoopRefuse)
#define PathLoopCap 24
static int pwRefused = 0;       // a loop was refused in this function: the walk goes no further

static void pwLoopRefuse(BlockNode *blk, uint32_t walks) {
    errorMsgNode((INode *)blk, ErrorLoopTangled,
        "This loop is too tangled for the borrow checker to follow: the references it passes between "
        "variables were still changing after %u walks of its body. Keep fewer references rotating "
        "through the loop (for example, hold an index instead of a reference, or move part of the body "
        "into a function)", walks);
    pwRefused = 1;
}

void *pathGrow(void *buf, uint32_t *cap, size_t size) {
    uint32_t old = *cap;
    *cap = old ? old << 1 : 16;
    void *grown = memAllocBlk(*cap * size);
    if (old)
        memcpy(grown, buf, old * size);
    return grown;
}

// Does the function being walked hold an 'await'? Then an operand list is
// walked in the order generation makes it (awaitOrder)
static int pwSeams = 0;

// The order to walk 'nodes' in: as written, but where a seam cuts it
// (awaitOrder). 'local' holds up to 8
static uint32_t *pwOrder(Nodes *nodes, uint32_t *local) {
    uint32_t cnt = nodes ? nodes->used : 0;
    uint32_t *order = cnt <= 8 ? local : (uint32_t *)memAllocBlk(cnt * sizeof(uint32_t));
    if (pwSeams)
        awaitOrder(nodes, order);
    else {
        for (uint32_t i = 0; i < cnt; ++i)
            order[i] = i;
    }
    return order;
}

// The value a method of an arena is handed whose death reads no borrow (no
// 'final' reading one): the arena takes it as no store (pwPartsStore), so the
// literal that is that value, and any literal that is a part of it, makes no
// join of its parts (pwJoinStores) either. Set by pwCall for the argument it
// evaluates, passed down a literal to its parts, NULL otherwise.
static INode *pwArenaValue = NULL;

// Is this type a borrowed reference: one whose referent belongs to another?
static int pwIsBorrowed(INode *typedcl) {
    return (typedcl->tag == RefTag || typedcl->tag == ArrayRefTag || typedcl->tag == VirtRefTag)
        && itypeGetTypeDcl(((RefNode *)typedcl)->region) == borrowRef;
}

// Does a value of this type carry a borrow? Asked only where the answer
// decides a loan set, and remembered per struct (itypeCarriesBorrow).
static int pwCarries(INode *type) {
    return type && !flowGateCarriesNone(type) && itypeCarriesBorrow(type);
}

// Does this type declare 'NoLoanMut', an arena? It holds what is stored in it
// through raw memory its fields do not show (Bug 51), so a variable of it is a
// holder though its type carries no borrow
static int pwIsNoLoanMut(INode *type) {
    return itypeIsArena(type);
}

// The walk's index for a variable, registering it the first time
static uint32_t pathVar(VarDclNode *var) {
    if (var->flowindex)
        return var->flowindex;
    if (nvars == varcap)
        pathVars = (PathVar *)pathGrow(pathVars, &varcap, sizeof(PathVar));
    uint32_t index = nvars++;
    PathVar *pv = &pathVars[index];
    pv->var = var;
    pv->holds = NULL;
    pv->pending = NULL;
    pv->loans = 0;
    pv->xstamp = 0;
    pv->jstamp = 0;
    pv->state = 0;
    pv->hmask = 0;
    pv->flagged = 0;
    pv->partmix = 0;
    pv->guardname = NULL;
    pv->narrow = 0;
    pv->narrowed = 0;
    pv->compound = 0;
    pv->indexed = 0;
    pv->swapped = 0;
    pv->guardlive = 0;
    pv->handed = NULL;
    pv->viaparm = 0;
    pv->tracked =pathDrops && flowDropTracked(var) && !flowMatchBound((INode *)var);
    pv->dies = pv->tracked && itypeNeedsFinal(var->vtype);
    // A holder is a local variable or a parameter whose type carries a
    // borrow: a borrowed reference, or a struct, tuple, array, 'Option' or
    // collection holding one (itypeCarriesBorrow). What a parameter holds,
    // the caller lent and froze: its caller loan (flowPathWalk), and whatever
    // is stored into it here. The temporary an operator changing its operand in place
    // borrows it through ('x += 1', 'v <- (a, b)') is the operator's own, as
    // a method's receiver is: 'k += k' reads 'k' while it is borrowed.
    pv->holder = var->scope > 0 && !(var->flags & FlagStatic) && var->namesym != tempName
        && (pwCarries(var->vtype) || pwIsNoLoanMut(var->vtype));
    pv->temp = 0;
    pv->initing = 0;
    pv->hascand = 0;
    pv->lastcand = NULL;
    var->flowindex = index;
    return index;
}

static void pathLogVar(uint32_t var) {
    PathVar *pv = &pathVars[var];
    if (nlog == logcap)
        pathLog = (PathEntry *)pathGrow(pathLog, &logcap, sizeof(PathEntry));
    PathEntry *entry = &pathLog[nlog++];
    entry->var = var;
    entry->holds = pv->holds;
    entry->pending = pv->pending;
    entry->state = pv->state;
    entry->hmask = pv->hmask;
}

void pathSetState(uint32_t var, uint8_t state) {
    if (pathVars[var].state == state)
        return;
    pathLogVar(var);
    pathVars[var].state = state;
    // The moves that hollowed it are held only while it may be hollow
    if (!(state & DropHollow))
        pathVars[var].hmask = 0;
}

void pathSetHollowMask(uint32_t var, uint32_t hmask) {
    if (pathVars[var].hmask == hmask)
        return;
    pathLogVar(var);
    pathVars[var].hmask = hmask;
}

void pathSetFacts(uint32_t var, PathSet *holds, PathSet *pending) {
    PathVar *pv = &pathVars[var];
    if (pv->holds == holds && pv->pending == pending)
        return;
    pathLogVar(var);
    if (holds && holds != pv->holds)
        loanHeldBy(var, holds);
    pv->holds = holds;
    pv->pending = pending;
}

// Undo every change since 'mark'
static void pathRollback(uint32_t mark) {
    while (nlog > mark) {
        PathEntry *entry = &pathLog[--nlog];
        pathVars[entry->var].holds = entry->holds;
        pathVars[entry->var].pending = entry->pending;
        pathVars[entry->var].state = entry->state;
        pathVars[entry->var].hmask = entry->hmask;
    }
}

// What the current path changed since 'mark': each variable once, as it is now
static PathDelta *pathDelta(uint32_t mark, PathSet *value) {
    ++stamp;
    uint32_t cnt = 0;
    for (uint32_t i = mark; i < nlog; ++i) {
        PathVar *pv = &pathVars[pathLog[i].var];
        if (pv->xstamp != stamp) {
            pv->xstamp = stamp;
            ++cnt;
        }
    }
    PathDelta *delta = (PathDelta *)memAllocBlk(sizeof(PathDelta) + cnt * sizeof(PathEntry));
    delta->next = NULL;
    delta->value = value;
    delta->cnt = cnt;
    ++stamp;
    cnt = 0;
    for (uint32_t i = mark; i < nlog; ++i) {
        uint32_t var = pathLog[i].var;
        PathVar *pv = &pathVars[var];
        if (pv->xstamp != stamp) {
            pv->xstamp = stamp;
            delta->ents[cnt].var = var;
            delta->ents[cnt].holds = pv->holds;
            delta->ents[cnt].pending = pv->pending;
            delta->ents[cnt].state = pv->state;
            delta->ents[cnt].hmask = pv->hmask;
            ++cnt;
        }
    }
    return delta;
}

// A path of a join that left the variable hollow: if an earlier one hollowed it
// by different parts, the release must be told which at run time (VarPartFlag)
static void pathJoinParts(PathVar *pv, uint8_t state, uint32_t hmask) {
    if (!(state & DropHollow) || hmask == 0)
        return;
    if (pv->jh && dropHollowShapesDiffer(pv->var, pv->jm1, hmask))
        pv->partmix = 1;
    if (!pv->jh)
        pv->jm1 = hmask;
    pv->jh = 1;
}

// Join the paths in 'deltas', each relative to the current state: a fact takes
// the union of every path's value, a path that did not change it contributing
// the current value -- as the current path itself does when 'withcurrent' is
// set. Returns whether anything changed.
static int pathJoin(PathDelta *deltas, int withcurrent) {
    ++stamp;
    uint32_t npaths = 0;
    uint32_t ntouched = 0;
    for (PathDelta *delta = deltas; delta; delta = delta->next) {
        ++npaths;
        for (uint32_t i = 0; i < delta->cnt; ++i) {
            PathEntry *entry = &delta->ents[i];
            PathVar *pv = &pathVars[entry->var];
            if (pv->jstamp != stamp) {
                pv->jstamp = stamp;
                pv->jcnt = 0;
                pv->jholds = NULL;
                pv->jpending = NULL;
                pv->jstate = 0;
                pv->jhmask = 0;
                pv->jh = 0;
                pv->jfirst = entry->holds;
                pv->japart = 0;
                if (ntouched == touchedcap)
                    touched = (uint32_t *)pathGrow(touched, &touchedcap, sizeof(uint32_t));
                touched[ntouched++] = entry->var;
            }
            else if (pathGpuChoices && pv->holder && !pv->japart)
                pv->japart = (uint8_t)loanNearApart(pv->jfirst, entry->holds, &pv->jla, &pv->jlb);
            ++pv->jcnt;
            pv->jholds = pathSetUnion(pv->jholds, entry->holds);
            pv->jpending = pathSetUnion(pv->jpending, entry->pending);
            pv->jstate |= entry->state;
            pv->jhmask |= entry->hmask;
            pathJoinParts(pv, entry->state, entry->hmask);
        }
    }
    int changed = 0;
    for (uint32_t i = 0; i < ntouched; ++i) {
        PathVar *pv = &pathVars[touched[i]];
        PathSet *holds = pv->jholds;
        PathSet *pending = pv->jpending;
        uint8_t state = pv->jstate;
        uint32_t hmask = pv->jhmask;
        if (withcurrent || pv->jcnt < npaths) {
            holds = pathSetUnion(holds, pv->holds);
            pending = pathSetUnion(pending, pv->pending);
            state |= pv->state;
            hmask |= pv->hmask;
            pathJoinParts(pv, pv->state, pv->hmask);
            if (pathGpuChoices && pv->holder && !pv->japart)
                pv->japart = (uint8_t)loanNearApart(pv->jfirst, pv->holds, &pv->jla, &pv->jlb);
        }
        // On a GPU target, a holder the paths gave different places is a
        // reference chosen at run time, refused if it is used again
        // (flowloan.h, "GPU targets")
        if (pv->japart)
            pending = pathSetAdd(pending, loanChosenPending(touched[i], pv->jla, pv->jlb));
        if (!pathSetEqual(holds, pv->holds) || !pathSetEqual(pending, pv->pending)) {
            pathSetFacts(touched[i], holds, pending);
            changed = 1;
        }
        if (state != pv->state) {
            pathSetState(touched[i], state);
            changed = 1;
        }
        if (hmask != pv->hmask) {
            pathSetHollowMask(touched[i], hmask);
            changed = 1;
        }
    }
    return changed;
}

static PathDelta *pathDeltaPush(PathDelta *list, PathDelta *delta) {
    delta->next = list;
    return delta;
}

// *********************
// The walk
// *********************

// The last call walked, and the loans it made itself of its receiver and the references it was lent
static FnCallNode *pwOwnCall = NULL;
static uint32_t pwOwnLoans[33];
static uint32_t pwOwnCnt = 0;

static PathSet *pwValue(INode **nodep, int move);
static PathSet *pwBlock(BlockNode *blk, int fnblock, int move);
static PathSet *pwLend(INode *site, Place *pl, INode *perm, int access, uint32_t *loan);
static void pwOwnerLent(Place *pl, uint32_t loan);
static void pwHolderDies(uint32_t var);
// A release, whose code no call node names (pwShapeStore's neighbour)
enum { PwDeath, PwHookAlloc, PwHookCopy };
static void pwShapeReleased(INode *site, INode *type, int hook, PathSet *holds);
static void pwTempDies(INode *site, INode *type, PathSet *holds);
static void pwTempRelease(uint32_t entry);
#define PwTempDying 0x80000000u     // an entry of 'temps' that is a release due, not a variable

// What a borrow made through a narrowed name, or the name's reference handed on, carries of
// its stand-in 'stand': all but the loan of the reference variable itself (loanIsRepoint).
// What was made from the reference stays where it points when the name is pointed elsewhere
static PathSet *pwNarrowCarried(uint32_t stand) {
    PathSet *all = pathVars[stand].holds;
    PathSet *carried = NULL;
    for (uint32_t i = 0; all && i < all->cnt; ++i) {
        if (!loanIsRepoint(loanOf(all->ids[i])))
            carried = pathSetAdd(carried, all->ids[i]);
    }
    return carried;
}
static PathSet *pwPlaceSlots(Place *pl, PathSet *holds);
static PathSet *pwLentSlots(Place *pl, PathSet *holds);
static int pwIsGuard(VarDclNode *var);
static void pwLockPoint(BlockNode *blk, INode *site, int kind);
static void pwHiddenLeaves(INode *node, PathSet *set, INode *valtype, int how);
static void pwHiddenStored(INode *node, PathSet *carried, INode *argtype, INode *stored, int how);

// The indexes of places holding a seam in an index (awaitChainLevels), whose
// arguments were walked first, in the order generation makes them (genlPlacePre):
// the walk of the place itself leaves them out
static INode **pwPreIdx = NULL;
static uint32_t pwPreCnt = 0;
static uint32_t pwPreCap = 0;

static int pwPreHas(INode *index) {
    for (uint32_t i = pwPreCnt; i > 0; --i) {
        if (pwPreIdx[i - 1] == index)
            return 1;
    }
    return 0;
}

// Walk the arguments of the indexes of each of 'places', innermost first from
// the first holding a seam, and note the indexes. Answers the mark to end at
static uint32_t pwPreBegin(Nodes *places) {
    uint32_t mark = pwPreCnt;
    INode **placep;
    uint32_t pcnt;
    for (nodesFor(places, pcnt, placep)) {
        int rootseam;
        Nodes *chain = awaitChainLevels(*placep, &rootseam);
        if (chain == NULL || rootseam)
            continue;
        INode **levelp;
        uint32_t lcnt;
        for (nodesFor(chain, lcnt, levelp)) {
            FnCallNode *level = (FnCallNode *)*levelp;
            INode **argp;
            uint32_t acnt;
            for (nodesFor(level->args, acnt, argp))
                pwValue(argp, 0);
            if (pwPreCnt == pwPreCap)
                pwPreIdx = (INode **)pathGrow(pwPreIdx, &pwPreCap, sizeof(INode *));
            pwPreIdx[pwPreCnt++] = *levelp;
        }
    }
    return mark;
}

// Is this a borrow whose holder may change what the reference it borrows points at? A
// writable borrow of a variable that holds a writing reference ('&mut r', '&uni r' for
// 'r &uni List'), or a '&uni' of a value holding one ('&uni h' for a struct with a
// '&uni' field, which it may write through, as a '&mut h' may not)
static int pwWritesBeyond(uint32_t loan) {
    INode *type = loanSiteType(loan);
    if (type == NULL || type->tag != RefTag)
        return 0;
    RefNode *borrow = (RefNode *)type;
    INode *target = itypeGetTypeDcl(borrow->vtexp);
    if (target->tag == RefTag || target->tag == ArrayRefTag || target->tag == VirtRefTag)
        return (permGetFlags(((RefNode *)target)->perm) & MayWrite) != 0;
    return (permGetFlags(borrow->perm) & MayWrite) && !(permGetFlags(borrow->perm) & MayAlias)
        && itypeCarriesBorrow(borrow->vtexp);
}

// A change made through a borrow of a reference variable ('**m' for 'm = &mut r', a
// callee handed '&mut r') is made through what that reference points at, '*r', whose
// loans are rooted at 'r' and so would not be met by an access of 'm'. Each borrow
// that writes, among those 'holds', of a variable's own storage, is asked as an access
// of what that variable points at: the part 'pl' names of it, or all of it. A
// variable holding no reference has no loan rooted that way, so nothing is met
static void pwAccessBeyond(PathSet *holds, Place *pl, int access, INode *node) {
    if (holds == NULL)
        return;
    for (uint32_t i = 0; i < holds->cnt; ++i) {
        uint32_t loan = loanOf(holds->ids[i]);
        Place *of = loanPlaceOf(holds->ids[i]);
        if (loanFromCaller(loan) || !loanWrites(loan) || of->deref || !pathVars[of->var].loans || !pwWritesBeyond(loan))
            continue;
        Place through;
        memset(&through, 0, sizeof(through));
        through.var = of->var;
        through.deref = 1;
        if (pl) {
            through.nsteps = pl->nsteps;
            memcpy(through.steps, pl->steps, pl->nsteps * sizeof(pl->steps[0]));
        }
        loanAccessBeyond(&through, access, node);
    }
}

// An access that may change what is there
static int pwAccessChanges(int access) {
    return access == AccessWrite || access == AccessBorrowMut || access == AccessBorrowUni
        || access == AccessMove || access == AccessReplace;
}

// An access to a place, asked of borrow freezing only when some loan is rooted
// at the place's variable: what kind of access it is is not worked out otherwise.
// A change made through a reference read through another is asked of what the
// borrows the root holds reach, too (pwAccessBeyond)
#define pwAccess(pl, access, node) \
    do { \
        if (pathVars[(pl)->var].loans) loanAccess((pl), (access), (node)); \
        if ((pl)->deref && (pl)->far && pwAccessChanges(access)) \
            pwAccessBeyond(pathVars[(pl)->var].holds, (pl), (access), (node)); \
    } while (0)

// A variable named as an expression, or NULL
static VarDclNode *pwNamedVar(INode *node) {
    if (!(isNameUseNode(node) && isExpNode(node)))
        return NULL;
    INode *dcl = ((NameUseNode *)node)->dclnode;
    return dcl && dcl->tag == VarDclTag ? (VarDclNode *)dcl : NULL;
}

// The copy flow typing makes of a shared reference it narrowed ('-narrow', or one
// condition's own, FlagNarrowCopy) reads what the name points at when the copy is made.
// Where the name has a stand-in, a store or call since the test may have pointed it at
// another value, and the copy is the use that meets it. Pointed elsewhere after the copy
// is made, the name is still read through the copy, where it pointed. '-narrow' is walked
// as a value; a condition's own copy is walked as the place a member is reached through
static void pwNarrowCopy(INode *node) {
    if (!pathLoans || !(node->flags & FlagNarrowCopy))
        return;
    VarDclNode *var = pwNamedVar(((CastNode *)node)->exp);
    if (var == NULL)
        return;
    uint32_t index = pathVar(var);
    if (pathVars[index].narrow)
        loanUse(pathVars[index].narrow, node);
}

// The loans a value read from this place carries, if its type carries any:
// everything its root variable holds (holders are whole variables), but for
// a field of a struct declaring lifetimes, what its slots hold (pwPlaceSlots).
// Read from the variable's own storage, they are near or far as they are
// there; read from where it points, which of them that value's borrows point
// at is not known, so every one is near -- but for a caller loan of the place
// a parameter's own reference points at, which nothing read there points at.
static PathSet *pwPlaceHolds(Place *pl, INode *node) {
    PathVar *pv = &pathVars[pl->var];
    if (!pv->holder || !pwCarries(((IExpNode *)node)->vtype))
        return NULL;
    return pwPlaceSlots(pl, pl->deref ? pathSetThrough(pv->holds) : pv->holds);
}

static int pwReachesPtr(INode *type, int depth);

// A value read from a place whose type holds borrows but only ''static' ones
// carries only the loans rooted at a global: every way a value is put in such
// a place gives it no other (pwStaticOnly), so a loan that ends is only the
// over-approximation of a whole holder's loans, read through a part of it
static PathSet *pwGlobalRead(INode *type, PathSet *holds) {
    if (!pathLoans || holds == NULL || type == NULL || !itypeCarriesBorrow(type)
            || itypeCarriesEndingBorrow(type) || pwReachesPtr(type, 0))
        return holds;
    PathSet *kept = holds;
    for (uint32_t k = 0; k < holds->cnt; ++k) {
        if (!loanIsGlobal(loanOf(holds->ids[k])))
            kept = pathSetWithout(kept, holds->ids[k]);
    }
    return kept;
}

// A temporary as the root of a place ('*make()', 'make().x', an owner made
// here and lent to a call): its value is walked, and it gets a stand-in
// variable, which holds what that value carries and ends where the temporary
// dies (pwTempsEnd). A borrow of it is a loan rooted there, so a holder still
// holding one when it ends, used again, is refused, as for a local leaving
// its scope; and one returned or stored beyond the function is a loan of the
// function's own storage.
static uint32_t pwTemp(TempNode *temp) {
    PathSet *holds = pwValue(&temp->exp, temp->takes);
    // (released after its stand-in's variable, so entered first)
    if (!temp->kept)
        pwTempDies((INode *)temp, temp->vtype, holds);
    if (temp->walkvar == NULL) {
        VarDclNode *var = newVarDclFull(tempName, VarDclTag, temp->vtype, (INode *)immPerm, NULL);
        inodeLexCopy((INode *)var, (INode *)temp);
        var->scope = 2;         // the function's own, but nobody's to release
        var->flowtracked = 1;
        temp->walkvar = var;
    }
    uint32_t index = pathVar(temp->walkvar);
    PathVar *pv = &pathVars[index];
    pv->temp = 1;
    pv->holder = pwCarries(temp->vtype);
    if (pv->holder)
        pathSetFacts(index, holds, NULL);
    if (ntemps == tempcap)
        temps = (uint32_t *)pathGrow(temps, &tempcap, sizeof(uint32_t));
    temps[ntemps++] = index;
    return index;
}

// The temporaries made since 'mark' die, the newest first, as a scope's
// locals do (pwScopeEnd): each ends, which conflicts with a loan of it a
// holder still holds -- or that 'value', a value still being handed on, carries
static void pwTempsEnd(uint32_t mark, PathSet *value) {
    if (ntemps == mark)
        return;
    uint32_t flight = loanFlightMark();
    loanFlightPush(value, 0);
    for (uint32_t i = ntemps; i > mark; --i) {
        uint32_t index = temps[i - 1];
        if (index & PwTempDying) {
            pwTempRelease(index & ~PwTempDying);
            continue;
        }
        PathVar *pv = &pathVars[index];
        if (pv->holder && (pv->holds || pv->pending)) {
            pwHolderDies(index);
            pathSetFacts(index, NULL, NULL);
        }
        if (pv->loans) {
            Place pl = { index, 0, 0 };
            pwAccess(&pl, AccessEnd, (INode *)pv->var);
        }
    }
    loanFlightPop(flight);
    ntemps = mark;
}

// What the address of the place 'pl', already walked, rests on: what a borrow of it
// would hold (pwLend), with no access of its own. 'site' keys the loan of what an
// owner points at, where the place is there
static PathSet *pwPlaceRests(INode *site, Place *pl) {
    PathSet *held = NULL;
    // (what a variable holds in its own storage is not where that storage is)
    if (pl->deref) {
        held = pathVars[pl->var].holds;
        if (pl->far)
            held = pl->shared ? pathSetThrough(held) : pathSetUnsure(held);
        held = pwLentSlots(pl, held);
    }
    if (pl->ownertype) {
        uint32_t id = loanMake(site, pl, (INode *)mutPerm);
        if (id) {
            pwOwnerLent(pl, id);
            held = pathSetAdd(held, id);
        }
    }
    if (pl->narrow)
        held = pathSetUnion(held, pathVars[pl->narrow].holds);
    return pathSetUnion(held, pl->kept);
}

// A place's address is made before its index and used after it (genlAddr; an element
// borrowed where it lies is reached the same way), so the address is a borrow held
// while the index is walked: a stand-in holds the borrows it rests on, and reaching the
// element is its use. A change of shape or variant the index made is refused, as is a
// move, a replacement, a store or a mutable borrow of what was borrowed; reading it is
// not (loanUse). 'rests' is what the address rests on: nothing, for a place in a
// variable's own storage, which none of those moves. Returns the stand-in, or 0
static uint32_t pwIndexStandIn(INode *index, PathSet *rests) {
    PathSet *holds = NULL;
    for (uint32_t i = 0; rests && i < rests->cnt; ++i) {
        // (a far loan is of what the place holds, not of where the place is)
        if (!(rests->ids[i] & LoanFar))
            holds = pathSetAdd(holds, rests->ids[i]);
    }
    if (holds == NULL)
        return 0;
    VarDclNode *var = newVarDclFull(tempName, VarDclTag, ((IExpNode *)index)->vtype, (INode *)immPerm, NULL);
    inodeLexCopy((INode *)var, index);
    var->scope = 2;
    var->flowtracked = 1;
    uint32_t stand = pathVar(var);
    pathVars[stand].holder = 1;
    pathVars[stand].tracked = 0;
    pathVars[stand].dies = 0;
    pathVars[stand].indexed = 1;
    pathSetFacts(stand, holds, NULL);
    return stand;
}

static void pwIndexUse(uint32_t stand, INode *index) {
    if (stand) {
        loanUse(stand, index);
        pathSetFacts(stand, NULL, NULL);
    }
}

// Does an index (each dimension's, a range's two ends) do no more than read?
static int pwIndexOnlyReads(INode *index) {
    INode **argsp;
    uint32_t cnt;
    for (nodesFor(((FnCallNode *)index)->args, cnt, argsp)) {
        if (!flowGateOnlyReads(*argsp))
            return 0;
    }
    return 1;
}

static void pwStep(Place *pl, uintptr_t step) {
    if (pl->nsteps < PlaceMaxSteps)
        pl->steps[pl->nsteps++] = step;
}

static int pwPlace(INode **nodep, Place *pl, PathSet **base);

// A field step taken first from the root, where the root's loans are tagged
// by the slots of the struct the field is of -- the variable's own type, or
// what the variable, a borrowed reference, points at (flowloan.h): the place
// reaches only what that field's slots hold. A folded field's copy is reached
// through another, whose slots it does not say.
static void pwSlotStep(Place *pl, NameUseNode *fielduse) {
    if (pl->nsteps != 0 || pl->far || pl->slotted)
        return;
    // Asked of nearly every field step, so the common answer, a struct
    // declaring no lifetimes, is found looking through one name use; a type
    // reached otherwise is left unfiltered, which only carries more
    INode *tagtype = pl->deref ? pl->referent : pathVars[pl->var].var->vtype;
    if (tagtype == NULL)
        return;
    INode *dcl = tagtype->tag == NameUseTag ? ((NameUseNode *)tagtype)->dclnode : tagtype;
    if (dcl == NULL || dcl->tag != StructTag)
        return;
    FieldDclNode *field = (FieldDclNode *)fielduse->dclnode;
    if (((StructNode *)dcl)->lifeparms == NULL) {
        // A generic instance's type parameters are its slots (row 1410)
        if (((StructNode *)dcl)->instnode == NULL && ((StructNode *)dcl)->basetrait == NULL)
            return;
        if (field == NULL || field->tag != FieldDclTag || field->hop || !lifeTpSlotted(dcl))
            return;
        pl->slotted = (StructNode *)dcl;
        pl->slots = lifeTpFieldSlots(pl->slotted, field);
        return;
    }
    if (field == NULL || field->tag != FieldDclTag || field->hop)
        return;
    pl->slotted = (StructNode *)dcl;
    pl->slots = lifeFieldSlots(pl->slotted, field);
}

// What a value read from a place, or a borrow of it, carries of the loans its
// root holds ('holds', as the walk reads them there): where the place is a
// field of a struct declaring lifetimes, only the loans its slots hold, and
// those with no tag; and, unless it is the root's own value or the whole of
// what the root points at, of the type the tags are of, no tag
static PathSet *pwPlaceSlots(Place *pl, PathSet *holds) {
    if (pl->slotted)
        holds = pathSetSlots(holds, lifeSlotsReach(pl->slotted, pl->slots));
    return pl->nsteps > 0 || pl->far ? pathSetUntagged(holds) : holds;
}

// What a borrow of a place carries of the loans its root holds. Past a reference
// read from a field of a struct declaring lifetimes, the borrow points into what
// that reference does, so it keeps the reference's own lifetime as well as what
// the pointee holds ('&*s.big' of 'big: &'c i64' borrows what 'c does)
static PathSet *pwLentSlots(Place *pl, PathSet *holds) {
    if (pl->slotted)
        holds = pathSetSlots(holds, lifeSlotsReach(pl->slotted, pl->far ? pl->slots | pl->ownslots : pl->slots));
    return pl->nsteps > 0 || pl->far ? pathSetUntagged(holds) : holds;
}

// Set by pwPlace when the place's own variable was a marked move's: its use
// was the move, checked there
static int pwMoved = 0;

// Candidates for a variable's last use (RefCountNode.cand), decided by the
// walk: the name use being walked as one and the node wrapping it, and every
// candidate met this walk with the slot holding it. A candidate that a later
// read of its variable, or a conflicting live borrow, fails makes the walk be
// made again without it (flowPathWalk); the last walk's survivors become
// moves (pwCandApply)
typedef struct {
    INode **slot;
    RefCountNode *rc;
} PathCand;
static INode *pwCandUse = NULL;
static INode *pwCandSite = NULL;
static RefCountNode *pwCandRc = NULL;
static PathCand *pwCands = NULL;
static uint32_t npwCands = 0;
static uint32_t pwCandCap = 0;
static int pwCandOff = 0;       // this walk makes no candidates: a seam, or a generator
uint32_t pathCandNew = 0;       // candidates failed in this walk

// Walk a counted local's or parameter's read that may be its last use: as a
// move, in the state of the variable on each path
static PathSet *pwCandidate(INode **nodep, RefCountNode *rc, int move) {
    INode *use = rc->exp;
    VarDclNode *var = isNameUseNode(use) && ((NameUseNode *)use)->dclnode->tag == VarDclTag
        ? (VarDclNode *)((NameUseNode *)use)->dclnode : NULL;
    if (var == NULL || !pathDrops || pwCandOff || rc->cand != RefCandOpen || !pathVars[pathVar(var)].tracked)
        return pwValue(&rc->exp, move);
    if (npwCands == pwCandCap)
        pwCands = (PathCand *)pathGrow(pwCands, &pwCandCap, sizeof(PathCand));
    pwCands[npwCands].slot = nodep;
    pwCands[npwCands++].rc = rc;
    pathVars[pathVar(var)].hascand = 1;
    INode *svuse = pwCandUse;
    INode *svsite = pwCandSite;
    RefCountNode *svrc = pwCandRc;
    pwCandUse = use;
    pwCandSite = (INode *)rc;
    pwCandRc = rc;
    PathSet *holds = pwValue(&rc->exp, move);
    pwCandUse = svuse;
    pwCandSite = svsite;
    pwCandRc = svrc;
    return holds;
}

// The walk found no read of the variable after these on any path, and no
// conflicting live borrow: they move. The count they would have added is not
// added, and the variable gives up its value there (FlagMoveOut, as
// a marked move's), so its release at its scope's end is skipped on that path
static void pwCandApply() {
    for (uint32_t i = 0; i < npwCands; ++i) {
        RefCountNode *rc = pwCands[i].rc;
        if (rc->cand != RefCandOpen)
            continue;
        if (*pwCands[i].slot != (INode *)rc) {
            errorUnreachable((INode *)rc, "a counted read the walk met in a slot that does not hold it");
            continue;
        }
        rc->cand = RefCandMoved;
        rc->exp->flags |= FlagMoveOut;
        *pwCands[i].slot = rc->exp;
    }
}

// A read of a variable, or a move of it, that meets the state a candidate's move
// left: the candidate that moved it last fails instead (the variable is read
// again, so the candidate was not its last use). True when that settles the
// matter: the walk is made again without it
int pathCandFail(uint32_t var, uint8_t state) {
    PathVar *pv = &pathVars[var];
    if (!pv->hascand || !(state & DropMoved))
        return 0;
    if (pv->lastcand) {
        ((RefCountNode *)pv->lastcand)->cand = RefCandFailed;
        pv->lastcand = NULL;
        ++pathCandNew;
        return 1;
    }
    return pathCandNew > 0;
}

// A candidate's move conflicts with a live borrow of its variable, used again
// after it: the candidate fails
int pathCandFailAccess(INode *access) {
    if (access->tag != RefCountTag || ((RefCountNode *)access)->cand != RefCandOpen)
        return 0;
    ((RefCountNode *)access)->cand = RefCandFailed;
    ++pathCandNew;
    return 1;
}

// The drop-flag client's check of a use of a place's root variable, the
// owner of the value for a match's binding
static void pwDropUse(Place *pl, INode *node, int borrow) {
    if (!pathDrops || pl->deref)
        return;
    VarDclNode *var = pathVars[pl->var].var;
    VarDclNode *owner = flowDropOwner(var);
    dropUse(owner == var ? pl->var : pathVar(owner), pl->use ? pl->use : node, borrow);
}

// Is an index known as the program is compiled: a literal, or a named
// constant, through the casts type check wraps it in?
static int pwIsLitIndex(INode *arg) {
    while (arg->tag == CastTag)
        arg = ((CastNode *)arg)->exp;
    if (isNameUseNode(arg) && ((NameUseNode *)arg)->dclnode && ((NameUseNode *)arg)->dclnode->tag == ConstDclTag)
        return 1;
    return arg->tag == ULitTag;
}

// May other references reach what this reference points at? Every permission
// but 'uni' may alias.
static int pwMayAlias(INode *reftype) {
    return (permGetFlags(((RefNode *)reftype)->perm) & MayAlias) != 0;
}

// May a holder other than this reference change what it points at while it is
// used? Every permission that may alias and does not allow interior references
// (MayIntRefSum, as castSumInterior reads it): 'mut', 'mut1' (permWriterFlags),
// 'ro' (its holder only promises not to), and a lock permission, whose value is
// reached by a borrow taking the lock. Not 'imm' or a held lock's: nothing else
// changes what they reach.
static int pwMayAliasWritten(INode *reftype) {
    return pwMayAlias(reftype) && !(permWriterFlags(((RefNode *)reftype)->perm) & MayIntRefSum)
        && itypeGetTypeDcl(((RefNode *)reftype)->perm) != (INode *)opaqPerm;
}

// Does a borrowed reference holding 'holds' point only where no other name writes? It does when
// every borrow it may hold (only the near loans are where it points: flowloan.h) is of an
// element a method returned out of its receiver's own block (pwElemView), the receiver reached
// through a reference nothing writes by ('imm'; not 'ro', 'mut', 'mut1': Place.shwrite), or is
// what a caller lent through a parameter of such a reference, the one the receiver was reached by
// (a reborrow carries it): the element is then in an 'imm' path, though the '&' the method
// returned says only that its holder may not write. Anything else keeps what the reference's
// type says: a borrow of a local, a global, what a caller lent through a reference that may be
// written by, a borrow the method may have made of something it merely reaches (a '&mut' field
// of the receiver, a global), and a reference holding nothing the walk knows of.
static int pwHoldsUnwritten(PathSet *holds) {
    if (holds == NULL)
        return 0;
    int elems = 0;
    for (uint32_t i = 0; i < holds->cnt; ++i) {
        uint32_t entry = holds->ids[i];
        if (entry & LoanFar)
            continue;
        Place *lp = loanPlaceOf(entry);
        if (loanElemView(entry) && lp->shared && !lp->shwrite) {
            elems = 1;
            continue;
        }
        if (!loanIsCallerOwn(entry))
            return 0;
        INode *parmtype = itypeGetTypeDcl(pathVars[lp->var].var->vtype);
        if ((parmtype->tag != RefTag && parmtype->tag != ArrayRefTag) || pwMayAliasWritten(parmtype))
            return 0;
    }
    return elems;
}

// Does a reference holding 'holds' point at a place whose way others may write by
// (Place.uniway)? A borrow of it ('&**o', '&uni **o') kept in a variable promises no
// more than that place does, whatever its own permission says: freezing the owner it
// was read from stops that name only
static int pwHoldsUniway(PathSet *holds) {
    if (holds == NULL)
        return 0;
    for (uint32_t i = 0; i < holds->cnt; ++i) {
        if (!(holds->ids[i] & LoanFar) && loanPlaceOf(holds->ids[i])->uniway)
            return 1;
    }
    return 0;
}

// May another holder write by the way to the reference at the place 'pl' (Place.uniway)?
// Not where 'pl' is just what a borrow made through a lock points at ('g' of '&mut *shared',
// the loan rooted at the lock's guard): no other holder reaches it while the lock is held
static int pwIsGuard(VarDclNode *var);
static int pwWayWritten(Place *pl) {
    if (pl->uniway)
        return 1;
    if (!pl->shwrite)
        return 0;
    PathSet *holds = pl->deref && pl->nsteps == 0 ? pathVars[pl->var].holds : NULL;
    if (holds == NULL)
        return 1;
    int locked = 0;
    for (uint32_t i = 0; i < holds->cnt; ++i) {
        if (holds->ids[i] & LoanFar)
            continue;
        if (!pwIsGuard(pathVars[loanPlaceOf(holds->ids[i])->var].var))
            return 1;
        locked = 1;
    }
    return !locked;
}

// The place reached through the reference 'ref' evaluates to. Through a
// borrowed reference it is a root of its own, what the reference points at,
// keyed by the variable the reference is read from; through an owning one, a
// step further along the reference's own place. Nothing is tracked through a
// raw pointer, or through a reference that is not read from a variable. A
// reference that may alias makes the path shared from there on.
static int pwIsOwnedLent(CastNode *cast);

// A stand-in variable for the reference a compound assignment's temporary borrowed
// (pwCompoundPlace): it holds what is given it, and ends with the statement as a temporary
// does (pwTempsEnd)
static uint32_t pwStandIn(INode *ref, PathSet *holds) {
    VarDclNode *var = newVarDclFull(tempName, VarDclTag, ((IExpNode *)ref)->vtype, (INode *)immPerm, NULL);
    inodeLexCopy((INode *)var, ref);
    var->scope = 2;
    var->flowtracked = 1;
    uint32_t index = pathVar(var);
    PathVar *pv = &pathVars[index];
    pv->temp = 1;
    pv->holder = pwCarries(var->vtype);
    if (pv->holder)
        pathSetFacts(index, holds, NULL);
    if (ntemps == tempcap)
        temps = (uint32_t *)pathGrow(temps, &tempcap, sizeof(uint32_t));
    temps[ntemps++] = index;
    return index;
}

// The stand-in for a borrowed reference that is no place: the value of a block, an 'if', a
// 'match', a slice borrow, an assignment or a call, or an element or field of a value made
// here. Which place it points at the walk does not say, so a dereference of it is read as
// through a name given that value ('let r = pick(&a, &b); *r'): through every place the
// value's loans name, a call's being those its signature gives its result.
// It is a temporary of its statement, and what it holds is dropped when the statement ends: a
// view made through it keeps what the reference borrowed in its own Loan.way (row 909). One
// variable per dereference, so that a loop's next walk finds the loans of it that the last one made
static uint32_t pwYieldStandIn(INode *ref, PathSet *holds) {
    uint32_t i = 0;
    while (i < nyields && yields[i].ref != ref)
        ++i;
    if (i == nyields) {
        VarDclNode *var = newVarDclFull(tempName, VarDclTag, ((IExpNode *)ref)->vtype, (INode *)immPerm, NULL);
        inodeLexCopy((INode *)var, ref);
        var->scope = 2;
        var->flowtracked = 1;
        if (nyields == yieldcap)
            yields = (PwYield *)pathGrow(yields, &yieldcap, sizeof(PwYield));
        yields[nyields].ref = ref;
        yields[nyields++].var = var;
    }
    uint32_t index = pathVar(yields[i].var);
    PathVar *pv = &pathVars[index];    pv->temp = 1;
    pv->holder = 1;
    pathSetFacts(index, holds, NULL);
    if (ntemps == tempcap)
        temps = (uint32_t *)pathGrow(temps, &tempcap, sizeof(uint32_t));
    temps[ntemps++] = index;
    return index;
}

// The loans in 'set' of borrows that may write, of where the reference points: what a view
// made through such a value keeps, as one made through '*&uni x' keeps that borrow's
// (pwDeref). A read-only borrow's is left to the stand-in, which a value read drops
static PathSet *pwWritingLoans(PathSet *set) {
    PathSet *writing = NULL;
    for (uint32_t i = 0; set && i < set->cnt; ++i) {
        if (!(set->ids[i] & LoanFar) && loanWrites(loanOf(set->ids[i])))
            writing = pathSetAdd(writing, set->ids[i]);
    }
    return writing;
}

// 'set' with each entry whose loan 'from' holds replaced by the loan a downcast's value
// holds instead (loanNarrow)
static PathSet *pwNarrowSet(PathSet *set, PathSet *from, INode *trait) {
    if (set == NULL || from == NULL)
        return set;
    PathSet *made = NULL;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        uint32_t entry = set->ids[i];
        if (pathSetHasLoan(from, loanOf(entry)))
            entry = (entry & ~LoanIdMask) | loanNarrow(loanOf(entry), trait);
        made = pathSetAdd(made, entry);
    }
    return made;
}

// Is 'refpl' the 'self' of an async generator's body: the frame, whose parameters and locals are
// its fields? While the body runs only the body reaches them: the executor and the wakers hold the
// frame as an opaque handle and follow nothing inside it (as under 'opaq'), so the '&mut' its 'next'
// is written with (the Iterator's signature) is no shared path to a field of it. What a field holds
// that others reach (an 'Rc[mut]') is shared where that is read.
static int pwIsAsyncFrameSelf(Place *refpl) {
    if (refpl->nsteps != 0 || refpl->deref || refpl->far || pwCurFn == NULL || !yieldAny())
        return 0;
    VarDclNode *var = pathVars[refpl->var].var;
    if (var == NULL || var->namesym != selfName)
        return 0;
    GenInfo *gen = yieldGenOf(pwCurFn);
    return gen != NULL && gen->isasync;
}

// The place a borrowed reference of type 'reftype', itself at the place 'refpl', points at
static void pwRefTarget(Place *pl, Place *refpl, INode *reftype) {
    int mayalias = pwMayAlias(reftype) && !pwIsAsyncFrameSelf(refpl);
    pl->var = refpl->var;
    pl->use = refpl->use;
    pl->deref = 1;
    pl->nsteps = 0;
    pl->via = refpl->nsteps > 0 && !refpl->deref && !refpl->far ? refpl->steps[0] : 0;
    pl->shared = mayalias;
    pl->sharedlen = 0;
    pl->shwrite = mayalias && pwMayAliasWritten(reftype)
        && !(refpl->nsteps == 0 && !refpl->deref && pwHoldsUnwritten(pathVars[refpl->var].holds));
    pl->uniway = (!mayalias && pwWayWritten(refpl))
        || (!pwMayAliasWritten(reftype) && refpl->nsteps == 0 && !refpl->deref
            && pwHoldsUniway(pathVars[refpl->var].holds));
    pl->owned = 0;
    // (a '&uni' lent out of such an owner is still what the owner holds)
    pl->ownwrite = !mayalias && refpl->ownwrite;
    pl->far = refpl->deref;
    pl->ownertype = NULL;
    pl->referent = refpl->nsteps == 0 && !refpl->deref ? ((RefNode *)reftype)->vtexp : NULL;
    // A reference read from a field of a struct declaring lifetimes
    // reaches only what that field's slots hold
    pl->slotted = refpl->slotted;
    pl->ownslots = refpl->slots;
    pl->slots = refpl->slotted && refpl->nsteps == 1 && !refpl->far
        ? lifeTargetSlots(refpl->slotted, refpl->slots, reftype) : refpl->slots;
    // What a narrowed name's own reference points at is the variant; what a
    // reference read from a field of the variant points at is not
    pl->narrow = refpl->nsteps == 0 && !refpl->deref ? refpl->narrow : 0;
    // Reached through a writing borrow, it lasts no longer than that one does
    pl->kept = refpl->kept;
}

// 'gives' is set for the reference an index with FlagBorrow is made on, which is no
// dereference: the index gives that borrow back as its own result
static int pwThrough(INode **refp, Place *pl, PathSet **base, int gives) {
    INode *reftype = iexpGetTypeDcl(*refp);
    if (reftype->tag != RefTag && reftype->tag != ArrayRefTag && reftype->tag != VirtRefTag) {
        *base = pwValue(refp, 0);
        return 0;
    }
    Place refpl;
    if (!pwPlace(refp, &refpl, base)) {
        // A borrow that any other value yields is held by a stand-in too, wherever it
        // is dereferenced (pwYieldStandIn). A borrow written here is not such a value:
        // a '&x', which pwDeref reads as the place borrowed, an owner lent by a recast
        // (pwOwnedLent), and what an index with FlagBorrow is made on ('gives'), whose
        // result is the borrow itself and keeps all it carries
        INode *written = *refp;
        while (written->tag == CastTag && !(written->flags & FlagConvert))
            written = ((CastNode *)written)->exp;
        if (!pwIsBorrowed(reftype) || written->tag == BorrowTag
            || ((*refp)->tag == CastTag && pwIsOwnedLent((CastNode *)*refp))
            || (gives && written->tag != ArrayBorrowTag))
            return 0;
        refpl.var = pwYieldStandIn(*refp, *base);
        refpl.deref = 0;
        refpl.nsteps = 0;
        refpl.shared = 0;
        refpl.sharedlen = 0;
        refpl.shwrite = 0;
        refpl.uniway = 0;
        refpl.owned = 0;
        refpl.ownwrite = 0;
        refpl.far = 0;
        refpl.use = *refp;
        refpl.ownertype = NULL;
        refpl.referent = NULL;
        refpl.slotted = NULL;
        refpl.slots = 0;
        refpl.via = 0;
        refpl.narrow = 0;
        refpl.kept = pwWritingLoans(*base);
    }
    if (pwIsBorrowed(reftype)) {
        // The reference itself is read: a variable it is read from that some
        // path reaching here did not give a value is refused
        pwDropUse(&refpl, *refp, 0);
        pwAccess(&refpl, AccessRead, *refp);
        pwRefTarget(pl, &refpl, reftype);
        return 1;
    }
    *pl = refpl;
    pl->ownertype = reftype->tag == RefTag || reftype->tag == VirtRefTag ? reftype : NULL;
    if (pwMayAliasWritten(reftype))
        pl->shwrite = 1;
    // A dereference cut off by the step limit is not marked shared: the place
    // then stands for more than itself, and is held to the stricter rule
    if (pl->nsteps < PlaceMaxSteps) {
        pwStep(pl, PlaceStepDeref);
        if (!pl->shared && pwMayAlias(reftype)) {
            pl->shared = 1;
            pl->sharedlen = pl->nsteps;
        }
    }
    // 'owned' is then 1 + the index of this dereference (Place.owned): the fields past it are
    // a collection another field's owner may own too
    if (pwMayAlias(reftype)) {
        pl->owned = pl->nsteps;
        if (!pwIsBorrowed(reftype) && pwMayAliasWritten(reftype))
            pl->ownwrite = 1;
    }
    return 1;
}

// The place a dereference of the reference 'refp' reaches: pwThrough, but '*&x' is 'x', so a
// borrow written where it is dereferenced gives the place borrowed, and what is done there
// is judged as it would be by the place's own name ('&(**&o)[0]' as '&(*o)[0]'). The borrow
// is still asked what it asks of the place. A read-only one ('&', '&imm') makes no loan:
// nothing holds it. One that may write ('&uni', '&mut') keeps its loan, which a view of
// what is dereferenced holds as long as it lives, so that '&*&uni x' promises of 'x' what
// '&uni x' does
static int pwDeref(INode **refp, Place *pl, PathSet **base) {
    INode **borrowp = refp;
    while ((*borrowp)->tag == CastTag && !((*borrowp)->flags & FlagConvert))
        borrowp = &((CastNode *)*borrowp)->exp;
    if ((*borrowp)->tag != BorrowTag)
        return pwThrough(refp, pl, base, 0);
    RefNode *borrow = (RefNode *)*borrowp;
    if (!pwPlace(&borrow->vtexp, pl, base))
        return 0;
    INode *perm = ((RefNode *)iexpGetTypeDcl((INode *)borrow))->perm;
    if (permGetFlags(perm) & MayWrite)
        pl->kept = pwLend((INode *)borrow, pl, perm, loanBorrowAccess(perm), NULL);
    else {
        pwDropUse(pl, (INode *)borrow, 1);
        if (pathLoans)
            pwAccess(pl, loanBorrowAccess(perm), (INode *)borrow);
    }
    return 1;
}

// Walk a place expression: the values inside it (an index, the reference it
// is reached through) are walked, and each holder named along it is used.
// Returns 1 and fills 'pl' when it is a place the walk tracks; otherwise walks
// it as a value, whose loans go in 'base'. The place itself is not accessed.
static int pwPlace(INode **nodep, Place *pl, PathSet **base) {
    INode *node = *nodep;
    *base = NULL;
    pl->narrow = 0;
    pl->kept = NULL;
    VarDclNode *var = pwNamedVar(node);
    if (var) {
        uint32_t index = pathVar(var);
        // A member of the variant named on a narrowed name is a use of what its
        // narrowing holds: a change of variant pending on that is refused here
        uint32_t narrow = (node->flags & FlagNarrowed) ? pathVars[index].narrow : 0;
        if (narrow)
            loanUse(narrow, node);
        // A holder's pending conflicts fire; any variable's live mark at a
        // seam does (pwSeam)
        if (pathVars[index].holder || pathVars[index].pending)
            loanUse(index, node);
        // Any other mention of a variable a candidate moved on some path, a
        // read through it ('r.n' of an owner 'r') as well as of it, fails that
        // candidate: dropUse does not look through an owning reference
        if (pathDrops && node != pwCandUse && pathVars[index].hascand && (pathVars[index].state & DropMoved))
            pathCandFail(index, pathVars[index].state);
        // A value moves out of it, or out through it, here (flowMoveSource
        // marked where): the variable owning the value no longer holds it
        if (pathDrops && (node->flags & (FlagMoveOut | FlagHollowOut))) {
            VarDclNode *owner = flowDropOwner(var);
            dropMove(owner == var ? index : pathVar(owner), node, (node->flags & FlagHollowOut) != 0);
            pwMoved = 1;
        }
        // A candidate for the variable's last use moves it here, as a marked
        // move would. The read of it that an earlier candidate's move makes
        // fails that candidate (dropMove), before this one is the latest
        else if (pathDrops && node == pwCandUse) {
            dropMove(index, node, 0);
            pathVars[index].lastcand = pwCandRc;
            pwMoved = 1;
        }
        pl->var = index;
        pl->deref = 0;
        pl->nsteps = 0;
        pl->shared = 0;
        pl->sharedlen = 0;
        pl->shwrite = 0;
        pl->uniway = 0;
        pl->owned = 0;
        pl->ownwrite = 0;
        pl->far = 0;
        pl->use = node;
        pl->ownertype = NULL;
        pl->referent = NULL;
        pl->slotted = NULL;
        pl->slots = 0;
        pl->via = 0;
        pl->narrow = narrow;
        return 1;
    }
    switch (node->tag) {
    case TempTag:
        pl->var = pwTemp((TempNode *)node);
        pl->deref = 0;
        pl->nsteps = 0;
        pl->shared = 0;
        pl->sharedlen = 0;
        pl->shwrite = 0;
        pl->uniway = 0;
        pl->owned = 0;
        pl->ownwrite = 0;
        pl->far = 0;
        pl->use = node;
        pl->ownertype = NULL;
        pl->referent = NULL;
        pl->slotted = NULL;
        pl->slots = 0;
        pl->via = 0;
        return 1;
    case CastTag:
        if (node->flags & FlagConvert)
            break;
        // An owner of 'Array[T]' lent as the slice it is indexed through
        // ('&o[a..<b]') is a borrow of the owner, whose loan the walk of it as
        // a value makes, not a place of its own
        if (iexpGetTypeDcl(node)->tag == ArrayRefTag && pwIsOwnedLent((CastNode *)node))
            break;
        pwNarrowCopy(node);
        return pwPlace(&((CastNode *)node)->exp, pl, base);
    case FldAccessTag:
    {
        FnCallNode *fld = (FnCallNode *)node;
        // A virtual reference's field is read through it, with no dereference injected
        int found = iexpGetTypeDcl(fld->objfn)->tag == VirtRefTag
            ? pwDeref(&fld->objfn, pl, base) : pwPlace(&fld->objfn, pl, base);
        if (!found)
            return 0;
        INode *methfld = fld->methfld;
        INode *holder = iexpGetTypeDcl(fld->objfn);
        if (holder->tag == RefTag)
            holder = itypeGetTypeDcl(((RefNode *)holder)->vtexp);
        if (methfld->tag == ULitTag)
            pwStep(pl, ((uintptr_t)((ULitNode *)methfld)->uintlit << 2) | 2);
        else if (holder->tag == StructTag && ((StructNode *)holder)->isunionc)
            pwStep(pl, PlaceStepUnion);
        else {
            pwSlotStep(pl, (NameUseNode *)methfld);
            pwStep(pl, (uintptr_t)((NameUseNode *)methfld)->namesym);
        }
        return 1;
    }
    case ArrIndexTag:
    {
        // A reference to an array and a slice are indexed with no dereference
        // injected. An index holding a seam is made first, and the place it
        // indexes reached after the seam, as generation does (genlAddr)
        FnCallNode *index = (FnCallNode *)node;
        uint16_t objtag = iexpGetTypeDcl(index->objfn)->tag;
        // (a place indexed more than once, a seam in several of its indexes,
        // makes every index first, the innermost's first: awaitChainLevels)
        uint32_t premark = pwPreCnt;
        if (pwSeams && awaitWithin((INode *)index) && !pwPreHas(node)) {
            Nodes *one = newNodes(1);
            nodesAdd(&one, node);
            premark = pwPreBegin(one);
        }
        int seamfirst = pwPreHas(node);
        // (with FlagBorrow the borrow indexed makes the reference the index gives, and is
        // no borrow dereferenced where it is written)
        int found = objtag == RefTag || objtag == ArrayRefTag || objtag == PtrTag
            ? ((node->flags & FlagBorrow) ? pwThrough(&index->objfn, pl, base, 1) : pwDeref(&index->objfn, pl, base))
            : pwPlace(&index->objfn, pl, base);
        // On a GPU target, elements holding references are picked only by a
        // literal index, so that the array breaks into separate values
        // (flowloan.h, "GPU targets"). What is indexed through a reference or
        // a slice holds such elements where what it points at does.
        INode *indexed = iexpGetTypeDcl(index->objfn);
        if (objtag == RefTag || objtag == ArrayRefTag)
            indexed = ((RefNode *)indexed)->vtexp;
        else if (objtag == PtrTag)
            indexed = ((StarNode *)indexed)->vtexp;
        int holdsrefs = pathGpuChoices && pwCarries(indexed);
        // The address of what is indexed is made already: what the index changes
        // must leave it good ('n.r[change(m)]', 'l[0].a[grow(&mut l)]')
        uint32_t stand = pathLoans && !seamfirst && !pwIndexOnlyReads(node)
            ? pwIndexStandIn(node, found ? pwPlaceRests(node, pl) : *base) : 0;
        // The reference made to reach the place ('base', or one kept with the place) is held by
        // nothing while the index is walked
        uint32_t mark = loanFlightMark();
        uint32_t flight = loanFlightPushHeld(found ? pl->kept : *base, NULL);
        INode **argsp;
        uint32_t cnt;
        for (nodesFor(index->args, cnt, argsp)) {
            if (!seamfirst)
                pwValue(argsp, 0);
            if (holdsrefs && !pwIsLitIndex(*argsp))
                loanIndexedRefs(node);
        }
        if (found)
            pl->kept = pathSetUnion(pl->kept, loanFlightGained(flight));
        else
            *base = pathSetUnion(*base, loanFlightGained(flight));
        loanFlightPop(mark);
        pwIndexUse(stand, node);
        if (found)
            pwStep(pl, PlaceStepElem);
        pwPreCnt = premark;
        return found;
    }
    case DerefTag:
        return pwDeref(&((StarNode *)node)->vtexp, pl, base);
    default:
        break;
    }
    *base = pwValue(nodep, 0);
    return 0;
}

// A borrow copied out of what a call lent ('*(&mut b.kids[i])', '*list.at(i)'): the value is what
// the place the call lent holds, so it carries what the call's receiver holds, not the loans the
// call made of the receiver itself. A read through a named reference drops them the same way
// (pathSetThrough). The reference to the slot itself, not read through, keeps its loan.
static int pwReadsOwnSlot(StarNode *deref) {
    INode *e = deref->vtexp;
    while (e->tag == BorrowTag || e->tag == DerefTag)
        e = e->tag == BorrowTag ? ((RefNode *)e)->vtexp : ((StarNode *)e)->vtexp;
    if (e->tag != FnCallTag || (FnCallNode *)e != pwOwnCall || pwOwnCnt == 0)
        return 0;
    // Only where the value read is itself a borrow
    return pwIsBorrowed(iexpGetTypeDcl((INode *)deref));
}

// 'set' without the loans listed
static PathSet *pwWithoutLoans(PathSet *set, uint32_t *loans, uint32_t cnt) {
    for (uint32_t k = 0; k < cnt; ++k) {
        for (uint32_t i = 0; set && i < set->cnt; ) {
            if (loanOf(set->ids[i]) == loans[k]) {
                set = pathSetWithout(set, set->ids[i]);
                i = 0;
            }
            else
                ++i;
        }
    }
    return set;
}

static PathSet *pwSlotRead(StarNode *deref, PathSet *base) {
    return pwReadsOwnSlot(deref) ? pwWithoutLoans(base, pwOwnLoans, pwOwnCnt) : base;
}

// May a copy of a value of this type write what a borrow it holds reaches? A reference does
// where its permission writes, or where what it points at holds a borrow of its own; any other
// value holding a borrow is taken to
static int pwCopiesWriter(INode *type) {
    if (!pwCarries(type))
        return 0;
    INode *dcl = itypeGetTypeDcl(type);
    if (dcl->tag != RefTag && dcl->tag != ArrayRefTag && dcl->tag != VirtRefTag)
        return 1;
    RefNode *ref = (RefNode *)dcl;
    return (permGetFlags(ref->perm) & MayWrite) != 0 || pwCarries(ref->vtexp);
}

// A place read, or moved when 'move' says the value goes to a new holder
static PathSet *pwPlaceValue(INode **nodep, int move) {
    Place pl;
    PathSet *base;
    int svmoved = pwMoved;
    pwMoved = 0;
    int found = pwPlace(nodep, &pl, &base);
    int moved = pwMoved;
    pwMoved = svmoved;
    if (!found) {
        if (base && (*nodep)->tag == DerefTag)
            base = pwSlotRead((StarNode *)*nodep, base);
        return base && pwCarries(((IExpNode *)*nodep)->vtype) ? base : NULL;
    }
    if (!moved)
        pwDropUse(&pl, *nodep, 0);
    // A candidate for its variable's last use is walked as the move it would be;
    // a live borrow of the variable that conflicts fails it (loanUse)
    int cand = pwCandUse == *nodep;
    int moves = cand || (move && iexpIsMove(*nodep));
    pwAccess(&pl, moves ? AccessMove : AccessRead, cand ? pwCandSite : *nodep);
    // A value (not a reference to one) holding a borrow of a part of itself,
    // moved: the new holder names its own storage, not the old place's
    if (pathLoans && !cand && move && moves && pwCarries(((IExpNode *)*nodep)->vtype)) {
        INode *movedtype = iexpGetTypeDcl(*nodep);
        if (movedtype->tag != RefTag && movedtype->tag != VirtRefTag && movedtype->tag != ArrayRefTag
            && movedtype->tag != PtrTag)
            loanSelfMoved(*nodep, &pl);
    }
    PathSet *holds = pwPlaceHolds(&pl, *nodep);
    // A narrowed reference handed on as it is points into the variant
    if (pl.narrow && !pl.deref && pl.nsteps == 0 && pwCarries(((IExpNode *)*nodep)->vtype))
        holds = pathSetUnion(holds, pwNarrowCarried(pl.narrow));
    // What is read through a writing borrow dereferenced where it is written
    // ('*&uni r') carries that borrow's loan too
    if (pwCarries(((IExpNode *)*nodep)->vtype))
        holds = pathSetUnion(holds, pl.kept);
    holds = pwGlobalRead(((IExpNode *)*nodep)->vtype, holds);
    // A borrow copied out of what a call lent, read through the call's result
    if ((*nodep)->tag == DerefTag)
        holds = pwSlotRead((StarNode *)*nodep, holds);
    // A copy of a '&mut' borrow is another name for what it borrows, wherever it goes: a
    // local, a field, a callee. A value read out of a variable the compiler made (what a
    // match or an operator holds what it works on in) names it no further than the program did
    if (!moves && !loanVarIsMade(pathVars[pl.var].var) && !iexpIsMove(*nodep)
            && pwCopiesWriter(((IExpNode *)*nodep)->vtype))
        loanCopied(holds);
    // A writing reference handed on as it is ('eat(r)', 'let q = r') lends what
    // it points at, which may have come to borrow from itself since it was made
    if (pathLoans && pwNamedVar(*nodep) && !loanVarIsMade(pathVars[pl.var].var)) {
        INode *type = iexpGetTypeDcl(*nodep);
        if (type->tag == RefTag && pwIsBorrowed(type) && pwCarries(((RefNode *)type)->vtexp)) {
            int writable = loanBorrowAccess(((RefNode *)type)->perm);
            Place at = pl;
            at.deref = 1;
            at.nsteps = 0;
            at.far = 0;
            at.referent = ((RefNode *)type)->vtexp;
            if (writable == AccessBorrowMut || writable == AccessBorrowUni)
                loanSelfLent(*nodep, &at, writable);
        }
    }
    // A holder moved away whole holds nothing here: its value, and the
    // finalizer that might read its borrows, went with the move
    if (moves && !pl.deref && pl.nsteps == 0 && pathVars[pl.var].holder)
        pathSetFacts(pl.var, NULL, NULL);
    return holds;
}

// A borrow: an access to what it borrows, and a new loan of it. What is
// borrowed through a holder -- a reborrow '&mut *r', or a borrow of the holder
// itself -- keeps everything that holder holds. 'aswrite' is the borrow an
// operator changing its operand in place takes ('++', '+='), which is a write.
static PathSet *pwBorrow(INode *node, int aswrite) {
    RefNode *borrow = (RefNode *)node;
    Place pl;
    PathSet *base;
    if (!pwPlace(&borrow->vtexp, &pl, &base))
        return base;
    INode *perm = ((RefNode *)iexpGetTypeDcl(node))->perm;
    return pwLend(node, &pl, perm, aswrite ? AccessWrite : loanBorrowAccess(perm), NULL);
}

// A loan of the place 'pl', already walked, made by 'site' with the
// permission 'perm': the access it makes, and the loans its value carries --
// the new one and whatever the holder at the place's root holds. 'loan'
// returns the new loan's id, if asked.
static PathSet *pwLend(INode *site, Place *pl, INode *perm, int access, uint32_t *loan) {
    // A borrow needs the value there: not moved out, and given on every path
    pwDropUse(pl, site, 1);
    if (!pathLoans) {
        if (loan)
            *loan = 0;
        return NULL;
    }
    pwAccess(pl, access, site);
    // A reference that may write a value holding a borrow of itself (asked of the
    // permission, a two-phase receiver being reserved as a read)
    int writable = loanBorrowAccess(perm);
    if (writable == AccessBorrowMut || writable == AccessBorrowUni) {
        INode *reftype = iexpGetTypeDcl(site);
        if ((reftype->tag == RefTag || reftype->tag == VirtRefTag || reftype->tag == ArrayRefTag)
            && pwCarries(((RefNode *)reftype)->vtexp))
            loanSelfLent(site, pl, writable);
    }
    // A container declaring 'NoLoanMut' (an arena) never moves what it lent,
    // whatever is done to it, so a borrow of the container itself needs it only
    // alive, as a borrow through a shared path does: two '&mut a' may be live
    // at once, and 'a.alloc(Spawner[2, &mut a])' is one call. '&uni' and
    // '&imm' still promise what they say.
    Place lent = *pl;
    if (access == AccessBorrow || access == AccessBorrowMut || access == AccessWrite) {
        INode *reftype = iexpGetTypeDcl(site);
        INode *referent = reftype->tag == RefTag ? itypeGetTypeDcl(((RefNode *)reftype)->vtexp) : NULL;
        if (referent && referent->tag == StructTag && ((StructNode *)referent)->lends == LendsNoLoanMut
            && !lent.shared) {
            lent.shared = 1;
            lent.sharedlen = lent.nsteps;
        }
    }
    uint32_t id = loanMake(site, &lent, perm);
    if (loan)
        *loan = id;
    // A borrow of a variable that holds a '&mut' reads it out, even read-only ('&r', a
    // closure's capture of 'r'): another name for what it borrows, whether a variable keeps
    // the borrow or a call is handed it
    INode *borrowed = iexpGetTypeDcl(site);
    if (!pl->deref && borrowed->tag == RefTag && pwCopiesWriter(((RefNode *)borrowed)->vtexp))
        loanCopied(pathVars[pl->var].holds);
    // A borrow through what a downcast gave, past an owner another holder may write through
    INode *narrowed = id ? loanNarrowedIn(pathVars[pl->var].holds) : NULL;
    if (narrowed && pl->ownwrite)
        loanHiddenSet(id, narrowed);
    else if (narrowed)
        loanNarrow(id, narrowed);
    // A borrow into what an owner points at: the owner stored over frees it (pwOwnerLent)
    if (pl->ownertype && id)
        pwOwnerLent(pl, id);
    // A writable borrow of a variable's own storage, of a value that may hold a reference: a
    // second name for what that reference borrows, so views through it are marked
    if (!pl->deref && (permGetFlags(perm) & MayWrite)) {
        INode *lentref = iexpGetTypeDcl(site);
        if (lentref->tag != RefTag || pwCarries(((RefNode *)lentref)->vtexp))
            loanShapeRefLent(pl->var);
    }
    // Only a holder holds loans, but for an operator's temporary (pwVarDcl).
    // The new loan is near: the borrow points at its place. What the root
    // holds is held there, so a borrow of the root's own storage ('&mut q',
    // '&mut h.f') reaches it a borrow further on: far. A reborrow through it
    // ('&mut *r', '&mut r.f') points where it does, so each loan stays as it
    // was. Through a reference read through another ('&**pp'), it points
    // further on: where that reference may alias, a copy of it would point
    // there too, so the place the outer one points at is no longer needed
    // (pathSetThrough); where it is 'uni', the borrow is a reborrow of it,
    // which lasts no longer than the outer borrow, as Rust's reborrow through
    // a '&'a mut &'b mut' lasts 'a, so every loan stays, near and far. A field
    // of a struct declaring lifetimes reaches only what its slots hold
    // (pwPlaceSlots).
    PathSet *held = pathVars[pl->var].holds;
    if (!pl->deref)
        held = pathSetLoansAs(held, 1);
    else if (pl->far)
        held = pl->shared ? pathSetThrough(held) : pathSetUnsure(held);
    PathSet *lentset = pathSetAdd(pwLentSlots(pl, held), id);
    // A borrow into the variant a name is narrowed to is a reference into it too
    if (pl->narrow)
        lentset = pathSetUnion(lentset, pwNarrowCarried(pl->narrow));
    return pathSetUnion(lentset, pl->kept);
}

// An owning reference coerced to a borrowed one ('let b: &i32 = u', 'u' a
// 'Uni[i32]'; or 'let b: &<mut App = v', 'v' a 'Uni[App]'): a borrow of what it
// owns, so 'u' may not be moved, replaced or ended while the borrow is used
static int pwIsOwnedLent(CastNode *cast) {
    INode *to = iexpGetTypeDcl((INode *)cast);
    INode *from = iexpGetTypeDcl(cast->exp);
    // An owner of 'Array[T]' lent as the slice is such a borrow too
    return (to->tag == RefTag || to->tag == VirtRefTag || to->tag == ArrayRefTag)
        && (from->tag == to->tag || (to->tag == ArrayRefTag && from->tag == RefTag))
        && pwIsBorrowed(to) && !pwIsBorrowed(from);
}

static PathSet *pwOwnedLent(CastNode *cast) {
    Place pl;
    PathSet *base;
    if (!pwThrough(&cast->exp, &pl, &base, 0))
        return base;
    INode *perm = ((RefNode *)iexpGetTypeDcl((INode *)cast))->perm;
    return pwLend((INode *)cast, &pl, perm, loanBorrowAccess(perm), NULL);
}

// The method a call calls, when its first argument is the method's receiver
static FnDclNode *pwMethod(FnCallNode *call) {
    if (call->args == NULL || call->args->used == 0 || !isNameUseNode(call->objfn))
        return NULL;
    INode *fn = ((NameUseNode *)call->objfn)->dclnode;
    if (fn == NULL || fn->tag != FnDclTag || !(fn->flags & FlagMethFld))
        return NULL;
    Nodes *parms = ((FnSigNode *)((FnDclNode *)fn)->vtype)->parms;
    return parms->used > 0 && ((VarDclNode *)nodesGet(parms, 0))->namesym == selfName ? (FnDclNode *)fn : NULL;
}

FnDclNode *flowCallMethod(FnCallNode *call) {
    return pwMethod(call);
}

// Is the method's parameter 'i', as declared, a borrow? Such an argument is
// not stored in an arena by a call ('ar.get(&key)'); one declared by value
// ('value: T') is, whatever T is
static int pwParmBorrowed(FnDclNode *meth, uint32_t i) {
    Nodes *parms = ((FnSigNode *)meth->vtype)->parms;
    if (i >= parms->used)
        return 0;
    INode *ptype = ((IExpNode *)nodesGet(parms, i))->vtype;
    // Only a borrow: a 'value: T' instanced with an owning reference ('Uni[X]', 'Rc[mut, X]') is a
    // value the arena owns and finalizes, so it is stored (row 1203)
    ptype = ptype ? itypeGetTypeDcl(ptype) : NULL;
    return ptype && pwIsBorrowed(ptype);
}

// Does a receiver's borrow with this access change it, so that it is
// two-phase: reserved while the arguments are walked, activated at the call?
static int pwTwoPhase(int access) {
    return access == AccessBorrowMut || access == AccessBorrowUni || access == AccessWrite;
}

// The access a receiver's borrow makes while it is reserved: a read-only
// borrow's, when it is two-phase
static int pwReserved(int access) {
    return pwTwoPhase(access) ? AccessBorrow : access;
}

// An element of an array borrowed where it lies, '&mut ls[i]', or the receiver a method of the
// element's type is called on ('ls[i][j]' for a list element, '&[]' the method): fnCallArrIndex
// makes it an index with FlagBorrow of the borrow of the array that it injects, '(&mut ls)[i]'.
// The element is lent from the array's own place with an element step, as a field is
// ('&mut s.f'), and not the array whole: a borrow into a list that is the element is then a
// borrow into a collection that changes shape, which the shape check follows (pwShapeLent).
// A multi-dimensional array's 'g[i][j]' is a chain of such indexes over the one injected borrow.
// Left to the old way where an index holds a seam, or the target chooses references at run time
static int pwIsElemBorrow(INode *node) {
    INode *index = node;
    while (index->tag == ArrIndexTag && (index->flags & FlagBorrow) && !(index->flags & FlagRange)) {
        index = ((FnCallNode *)index)->objfn;
        if (index->tag == BorrowTag)
            return !pathGpuChoices && !(pwSeams && awaitWithin(node));
    }
    return 0;
}

// The place of that element: the array's own place with a step for each index, lent with the
// permission the array was borrowed with. 'site' returns the injected borrow, which the loan is
// keyed by, as it was when the array was lent whole. Returns 0 if the array is no place the walk
// tracks (then 'base' is its value)
static int pwElemBorrowPlace(INode *node, Place *pl, PathSet **base, INode **perm, INode **site) {
    INode *arr = ((FnCallNode *)node)->objfn;
    if (arr->tag == BorrowTag) {
        if (!pwPlace(&((RefNode *)arr)->vtexp, pl, base))
            return 0;
        *perm = ((RefNode *)iexpGetTypeDcl(arr))->perm;
        *site = arr;
    }
    else if (!pwElemBorrowPlace(arr, pl, base, perm, site))
        return 0;
    pwStep(pl, PlaceStepElem);
    return 1;
}

// The arguments of the indexes, the innermost first. The array's address is made before
// them (pwIndexStandIn): 'pl' is its place, or NULL where it is no place the walk
// tracks, and 'base' then what it carries
static void pwElemBorrowIndexes(INode *node, Place *pl, PathSet *base) {
    INode *arr = ((FnCallNode *)node)->objfn;
    if (arr->tag != BorrowTag)
        pwElemBorrowIndexes(arr, pl, base);
    uint32_t stand = pathLoans && !pwIndexOnlyReads(node)
        ? pwIndexStandIn(node, pl ? pwPlaceRests(node, pl) : base) : 0;
    INode **argsp;
    uint32_t cnt;
    for (nodesFor(((FnCallNode *)node)->args, cnt, argsp))
        pwValue(argsp, 0);
    pwIndexUse(stand, node);
}

// An element borrow's indexes, walked after what it carries, 'lent', is made: nothing holds
// that meanwhile. 'pl' is the array's place, or NULL. Returns it, with what a store an index
// made gave it (pwLentGains)
static PathSet *pwElemBorrowAfter(INode *node, Place *pl, PathSet *lent) {
    uint32_t mark = loanFlightMark();
    uint32_t flight = loanFlightPushHeld(lent, NULL);
    pwElemBorrowIndexes(node, pl, pl ? NULL : lent);
    lent = pathSetUnion(lent, loanFlightGained(flight));
    loanFlightPop(mark);
    return lent;
}

// A method's receiver taken by reference: a loan of the receiver's place,
// whether borrowed here ('list.push(x)' is '(&mut list).push(x)', the borrow
// injected) or reached through a reference it is handed ('r.push(x)' for 'r
// &mut List' reborrows '*r', with the permission the method declared for
// 'self'). Its place, its loan and its access come back through 'pl', 'loan'
// and 'access'; 'loan' is 0 when the receiver is no place the walk tracks.
//
// The same lending is made of an argument of a free function whose result may
// hold a borrow of it (pwLentArg): 'reserve' is then 0, for such an argument is
// no two-phase borrow, and 'selftype' is its parameter's type.
static PathSet *pwLendRef(INode **recvp, INode *selftype, int lvalop, int reserve, Place *pl, uint32_t *loan,
        int *access) {
    INode *recv = *recvp;
    PathSet *base;
    *loan = 0;
    if (recv->tag == BorrowTag) {
        RefNode *borrow = (RefNode *)recv;
        if (!pwPlace(&borrow->vtexp, pl, &base))
            return base;
        INode *perm = ((RefNode *)iexpGetTypeDcl(recv))->perm;
        // An operator changing its operand in place writes it ('v <- x')
        *access = lvalop ? AccessWrite : loanBorrowAccess(perm);
        return pwLend(recv, pl, perm, reserve ? pwReserved(*access) : *access, loan);
    }
    // An owner lent as the receiver ('a.bump()', 'a' a 'Uni[R]' or a
    // 'Uni[App]'): a borrow of what it owns, as pwOwnedLent reads any other lent
    // owner, and not a borrowed reference read through, which would make the
    // path shared
    if (recv->tag == CastTag && pwIsOwnedLent((CastNode *)recv)) {
        if (!pwThrough(&((CastNode *)recv)->exp, pl, &base, 0))
            return base;
        INode *perm = ((RefNode *)iexpGetTypeDcl(recv))->perm;
        *access = loanBorrowAccess(perm);
        return pwLend(recv, pl, perm, reserve ? pwReserved(*access) : *access, loan);
    }
    // An element of an array lent where it lies ('ls[i][j]': 'ls[i]' is the receiver of the list's '&[]')
    if (pwIsElemBorrow(recv)) {
        INode *perm;
        INode *site;
        if (!pwElemBorrowPlace(recv, pl, &base, &perm, &site))
            return pwElemBorrowAfter(recv, NULL, base);
        *access = lvalop ? AccessWrite : loanBorrowAccess(perm);
        return pwElemBorrowAfter(recv, pl, pwLend(site, pl, perm, reserve ? pwReserved(*access) : *access, loan));
    }
    if (!pwIsBorrowed(iexpGetTypeDcl(recv)) || (selftype->tag != RefTag && selftype->tag != ArrayRefTag))
        return pwValue(recvp, 1);
    if (!pwThrough(recvp, pl, &base, 0))
        return base;
    INode *perm = ((RefNode *)selftype)->perm;
    *access = loanBorrowAccess(perm);
    return pwLend(recv, pl, perm, reserve ? pwReserved(*access) : *access, loan);
}

static PathSet *pwReceiver(FnCallNode *call, FnDclNode *meth, Place *pl, uint32_t *loan, int *access) {
    return pwLendRef(&nodesGet(call->args, 0), iexpGetTypeDcl(nodesGet(((FnSigNode *)meth->vtype)->parms, 0)),
        (call->flags & FlagLvalOp) != 0, 1, pl, loan, access);
}

// The signature the caller knows of what it calls: a function's or a method's
// declaration, or, for a call through a function value (a local, a parameter, a
// field, a call's result), the function type the value has. NULL where there is none
static FnSigNode *pwCalleeSig(FnCallNode *call) {
    INode *fnn = call->objfn;
    FnSigNode *callsig;
    if (isNameUseNode(fnn) && ((NameUseNode *)fnn)->dclnode != NULL && ((NameUseNode *)fnn)->dclnode->tag == FnDclTag)
        callsig = (FnSigNode *)((FnDclNode *)((NameUseNode *)fnn)->dclnode)->vtype;
    else
        callsig = (FnSigNode *)iexpGetDerefTypeDcl(fnn);
    return callsig != NULL && callsig->tag == FnSigTag ? callsig : NULL;
}

// The container an argument lends to what a call hands out: the argument at
// 'i' is a reference to a type that changes shape (shapeinfer.h), and the call's
// result may hold a borrow, or its store may. A method's receiver is lent this
// way always (pwReceiver); this is any other argument, of a function, a method or
// a call through a function value. NULL where it is not one.
static StructNode *pwLentArg(FnCallNode *call, uint32_t i, INode **parmtype) {
    if (call->flags & FlagLvalOp)
        return NULL;
    FnSigNode *callsig = pwCalleeSig(call);
    if (callsig == NULL || i >= callsig->parms->used)
        return NULL;
    // The parameter's type decides what is lent: a '&' parameter lends for reading
    // whatever the reference passed to it may write
    INode *argtype = iexpGetTypeDcl(nodesGet(callsig->parms, i));
    if (argtype->tag != RefTag && argtype->tag != ArrayRefTag)
        return NULL;
    *parmtype = argtype;
    INode *container = itypeGetTypeDcl(((RefNode *)argtype)->vtexp);
    // A reference to an array ('&mut Array[T]') lends the elements it points at
    if (container->tag == ArrayTag)
        container = itypeGetTypeDcl(arrayElemType(container));
    if (container->tag != StructTag || !shapeChanging((StructNode *)container))
        return NULL;
    return (StructNode *)container;
}

// The place an argument is read from: a variable, a field or a tuple's field, an
// element, or what a reference points at; else NULL. A recast of one borrowed
// reference to another (a lesser permission) is still read from there; one made
// through a raw pointer is not
static INode *pwReadPlace(INode *arg) {
    while (arg->tag == CastTag && !(arg->flags & FlagConvert)) {
        INode *from = iexpGetTypeDcl(((CastNode *)arg)->exp);
        INode *to = iexpGetTypeDcl(arg);
        if (from->tag != RefTag || to->tag != RefTag || !pwIsBorrowed(from))
            break;
        arg = ((CastNode *)arg)->exp;
    }
    if (pwNamedVar(arg) || arg->tag == FldAccessTag || arg->tag == DerefTag
            || (arg->tag == ArrIndexTag && !(arg->flags & (FlagBorrow | FlagRange))))
        return arg;
    return NULL;
}

// A reference handed to a function from a place holding it ('pick(s)',
// 'pick(h.r)', 'pick(rs[0])'), where the call's result may hold a borrow of it
// or the call may store one through another argument: a free function's, a
// function value's, or a method's non-receiver argument (a callable called as
// 'f(s)' is such a method, its callable the receiver): lent as '&mut *s' is, so
// what is handed out carries a loan of what 's' points at, the loan a store of
// the result into that same value is refused by (loanSelfStore). Without it the
// result carried only what 's' itself holds, and 's.cur = pick(s)' kept a
// borrow of its own storage unseen. Sets 'parmtype' to the parameter's type; 0
// where the argument is not such a reference.
static int pwLentByName(FnCallNode *call, uint32_t i, INode **parmtype) {
    if (call->flags & FlagLvalOp)
        return 0;
    INode *arg = nodesGet(call->args, i);
    if (!pwReadPlace(arg) || !pwIsBorrowed(iexpGetTypeDcl(arg))
            || (iexpGetTypeDcl(arg)->tag != RefTag && iexpGetTypeDcl(arg)->tag != ArrayRefTag))
        return 0;
    FnSigNode *callsig = pwCalleeSig(call);
    if (callsig == NULL || i >= callsig->parms->used)
        return 0;
    INode *argtype = iexpGetTypeDcl(nodesGet(callsig->parms, i));
    if (argtype->tag != RefTag && argtype->tag != ArrayRefTag)
        return 0;
    *parmtype = argtype;
    return 1;
}

// A holder's value dies -- at its scope's end, or stored over whole: if its
// finalizer may read a borrow it holds, that is a use of the holder
static void pwHolderDies(uint32_t var) {
    PathVar *pv = &pathVars[var];
    if (pv->pending && itypeDropReadsBorrow(pv->var->vtype))
        loanUse(var, (INode *)pv->var);
}

// How many borrows past its root variable a place lies: 0, the variable's own
// storage; 1, what the variable's own borrows point at, its near loans'
// places; 2, anything further, its far loans' places too
static int pwPlaceLevel(Place *pl) {
    return pl->deref ? (pl->far ? 2 : 1) : 0;
}

static int pwReachesPtr(INode *type, int depth);

// Can a value of this type read a borrow through a borrowed reference in it,
// from what that reference points at? Not where each one it holds points at a
// value that holds none ('&i64', and an 'Option', a tuple or a struct of such).
// What it cannot see into (a raw pointer, a virtual reference, a type past
// 'depth') may.
static int pwReadsBorrows(INode *type, int depth) {
    if (type == NULL || depth > 8)
        return 1;
    INode *dcl = itypeGetTypeDcl(type);
    switch (dcl->tag) {
    case RefTag:
    case ArrayRefTag: {
        INode *vtexp = ((RefNode *)dcl)->vtexp;
        if (pwIsBorrowed(dcl))
            return pwCarries(vtexp) || pwIsNoLoanMut(vtexp);
        return pwReadsBorrows(vtexp, depth + 1);
    }
    case ArrayTag:
        return pwReadsBorrows(arrayElemType(dcl), depth + 1);
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)dcl)->elems, cnt, nodesp)) {
            if (pwCarries(*nodesp) && pwReadsBorrows(*nodesp, depth + 1))
                return 1;
        }
        return 0;
    }
    case StructTag: {
        StructNode *strnode = (StructNode *)dcl;
        if (pwIsNoLoanMut(dcl) || (strnode->flags & TraitType && !strnode->derived) || pwReachesPtr(dcl, 0))
            return 1;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            INode *ftype = ((IExpNode *)*nodesp)->vtype;
            if (pwCarries(ftype) && pwReadsBorrows(ftype, depth + 1))
                return 1;
        }
        if (strnode->derived) {
            for (nodesFor(strnode->derived, cnt, nodesp)) {
                if (pwReadsBorrows(*nodesp, depth + 1))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 1;
    }
}

// A value carrying 'holds' is stored into the variable 'var', whole or in part.
// Whatever holds a borrow of its storage can read that value there, so holds
// its loans too, further on: as a borrow made after the store would (pwLend),
// whether the store names the variable or reaches it through another reference.
static void pwLentGains(uint32_t var, PathSet *holds) {
    if (!pathLoans || holds == NULL)
        return;
    for (uint32_t loan = loanOwnNext(var, 0); loan; loan = loanOwnNext(var, loan)) {
        uint32_t holder;
        for (uint32_t k = 0; (holder = loanMayHolder(loan, k)) != 0; ++k) {
            PathVar *pv = &pathVars[holder];
            if (holder == var || !pathSetHasLoan(pv->holds, loan) || !pwReadsBorrows(pv->var->vtype, 0))
                continue;
            PathSet *gain = pathSetLoansAs(pwPlaceSlots(loanPlaceOf(loan), holds), 1);
            if (pathSetWithin(gain, pv->holds))
                continue;
            pathSetFacts(holder, pathSetUnion(pv->holds, gain), pv->pending);
            pwLentGains(holder, gain);
        }
        // A value still being made that holds one, an earlier argument or
        // field, can read it there as a variable holding it can
        for (uint32_t f = 0; f < loanFlightMark(); ++f) {
            INode *operand = loanFlightOperand(f);
            if (!pathSetHasLoan(loanFlightHeld(f), loan)
                    || !pwReadsBorrows(operand && isExpNode(operand) ? ((IExpNode *)operand)->vtype : NULL, 0))
                continue;
            PathSet *gain = pathSetLoansAs(pwPlaceSlots(loanPlaceOf(loan), holds), 1);
            if (!pathSetWithin(gain, loanFlightHeld(f)))
                loanFlightGain(f, gain);
        }
    }
}

static int pwIsParm(VarDclNode *var);

// A value carrying 'holds' stored past the parameter 'pv''s own storage, where
// its reference ('held', what it holds before the store) may point beyond the
// function: the caller reads it after the function ends (pwHandedBack). A
// parameter given a reference to a local ('var') hands nothing back there.
static void pwHandedNote(PathVar *pv, PathSet *held, int beyond, PathSet *holds) {
    if (pathLoans && pwIsParm(pv->var) && loanMayPointOut(held, NULL, beyond))
        pv->handed = pathSetUnion(pv->handed, holds);
}

// The same for a store into a place of a parameter reached through an owner
// others may own too ('h.p' for 'h: Rc[mut, H]'): it is no borrow past the
// parameter's storage, and its caller reads it through that owner
static void pwHandedOwned(Place *pl, PathSet *holds) {
    PathVar *pv = &pathVars[pl->var];
    if (!pathLoans || !pl->owned)
        return;
    // A local that is a copy of such a parameter shares what the parameter shares, so a
    // store through it is read by the caller as one through the parameter is (1044)
    if (!pwIsParm(pv->var) && pv->viaparm)
        pv = &pathVars[pv->viaparm];
    else if (!pwIsParm(pv->var))
        return;
    pv->handed = pathSetUnion(pv->handed, holds);
}

static void pwStoreInto(uint32_t var, int from, int to, PathSet *holds);

// A store of 'holds' through a shared owner ('h.p = v' for 'h: Rc[mut, H]') lands in what every
// copy of that owner reaches, a parameter and the locals made from it ('let r = h'): each holds
// the value stored there, as the one it was stored through does, so a change a borrow in it
// would not survive is met by whichever is used after, or the caller reads (pwHandedOwned)
static void pwStoreSharers(Place *pl, int from, int to, PathSet *stored) {
    if (!pathLoans || !pl->owned)
        return;
    PathVar *pv = &pathVars[pl->var];
    uint32_t root = pwIsParm(pv->var) ? pl->var : pv->viaparm;
    if (root == 0)
        return;
    for (uint32_t i = 1; i < nvars; ++i) {
        if (i != pl->var && (i == root || pathVars[i].viaparm == root))
            pwStoreInto(i, from, to, stored);
    }
}

// A store of a value carrying 'holds' lands where a value holding 'refholds'
// points: in each place its near loans borrow (every loan's, for 'beyond').
// The holder rooted there holds those loans: as they are, where the loan
// borrows the holder's own storage, or far, where it borrows what the holder
// points at (a reborrow '&mut *r'). 'except' is the holder whose own
// reference this is, already given them.
static void pwStoreLands(PathSet *refholds, int beyond, PathSet *holds, uint32_t except) {
    if (refholds == NULL)
        return;
    for (uint32_t i = 0; i < refholds->cnt; ++i) {
        if ((refholds->ids[i] & LoanFar) && !beyond)
            continue;
        uint32_t loan = loanOf(refholds->ids[i]);
        uint32_t root = loanRoot(loan);
        PathVar *rv = &pathVars[root];
        if (root == except || !rv->holder)
            continue;
        PathSet *put = loanThrough(loan) ? pathSetLoansAs(holds, 1) : holds;
        // A tag is of the struct the reference points at, which is the
        // root's own only where the loan borrows the whole of it
        if (!loanWhole(loan))
            put = pathSetUntagged(put);
        if (loanThrough(loan))
            pwHandedNote(rv, rv->holds, 0, put);
        pathSetFacts(root, pathSetUnion(rv->holds, put), rv->pending);
        pwLentGains(root, put);
    }
}

// Which parameters' borrows this walk found reaching a return, or a store into
// what a parameter, or a local reaching one, holds (WarnLifetimeTie). The
// variable of each, by its index in the walk; NULL entries never
typedef struct PathReach {
    uint32_t var;
    uint8_t how;        // PwReachReturned, PwReachStored: or both
} PathReach;
enum { PwReachReturned = 1, PwReachStored = 2 };
static PathReach *pwReached = NULL;
static uint32_t npwReached = 0;
static uint32_t pwReachedCap = 0;

static int pwTieBlind = 0;

// Note the variables whose caller's lending 'set' carries, returned or stored
static void pwNoteReach(PathSet *set, uint8_t how) {
    if (!pathLoans || set == NULL)
        return;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        uint32_t var = loanViaVar(loanOf(set->ids[i]));
        if (var == 0)
            continue;
        uint32_t k = 0;
        while (k < npwReached && pwReached[k].var != var)
            ++k;
        if (k < npwReached) {
            pwReached[k].how |= how;
            continue;
        }
        if (npwReached == pwReachedCap)
            pwReached = (PathReach *)pathGrow(pwReached, &pwReachedCap, sizeof(PathReach));
        pwReached[npwReached].var = var;
        pwReached[npwReached++].how = how;
    }
}

// Does 'set' hold a loan of what a parameter lent?
static int pwHoldsParmReach(PathSet *set) {
    for (uint32_t i = 0; set && i < set->cnt; ++i) {
        uint32_t var = loanViaVar(loanOf(set->ids[i]));
        if (var && pwIsParm(pathVars[var].var))
            return 1;
    }
    return 0;
}

// A value carrying 'holds' stored into places reached from the variable
// 'var', 'from' to 'to' borrows past it (pwPlaceLevel): its own storage, or
// where it points, or further. The holder there holds those loans too,
// besides what it held: as its own where the store may land in its own
// storage, else far, since what is read back through it carries them. And so
// does each holder where it may land past 'var' (pwStoreLands), so that after
// 'let r = &mut outer; *r = v' or 'stash(&mut outer, v)', using 'outer' uses
// 'v''s loans.
static void pwStoreInto(uint32_t var, int from, int to, PathSet *holds) {
    PathVar *pv = &pathVars[var];
    if (holds == NULL || !pv->holder)
        return;
    if (pwIsParm(pv->var) || pwHoldsParmReach(pv->holds))
        pwNoteReach(holds, PwReachStored);
    PathSet *held = pv->holds;
    PathSet *put = from == 0 ? holds : pathSetLoansAs(holds, 1);
    if (to > 0)
        pwHandedNote(pv, held, to > 1, put);
    pathSetFacts(var, pathSetUnion(held, put), pv->pending);
    pwLentGains(var, put);
    if (to > 0)
        pwStoreLands(held, to > 1, holds, var);
}

// Does a place outlive this function? One rooted at a global does; one reached
// through an owner others may own too ('owned') may; what a borrowed reference
// points at ('deref') does when the reference may point beyond the function
// (loanMayPointOut), and a place further on ('far') when anything it reaches
// may. Anything else is this function's own, and a variable holding a shorter
// borrow there is the walk's to follow.
static int pwPlaceOutlives(Place *pl) {
    VarDclNode *dcl = pathVars[pl->var].var;
    if (dcl->scope == 0 || (dcl->flags & FlagStatic) || pl->owned)
        return 1;
    return pl->deref && loanMayPointOut(pathVars[pl->var].holds, pl->referent, pl->far);
}

// The signature of the function being walked
static FnSigNode *pwSig = NULL;

// The value 'val', carrying 'holds', is returned, or stored through '*p',
// where the function's own names type the place, as 'type': where that is a
// virtual reference bounded by ''a' ('&<Trait + 'a'), what it points at must
// hold only borrows lasting ''a' (lifetime.h, "Lifetime bounds"). A value
// made a virtual reference here, from a reference to a concrete type, holds
// that in its far loans: no borrow of this function's own storage, and of
// what the caller lent only a part the order says outlasts ''a'. One that is
// a virtual reference already is vouched for by its type, which a parameter's
// says in this function's names: its bound, or with none its own lifetime
// (Rust's default for '&'r dyn Trait'), must outlast ''a'. One read out of a
// struct's field has its type in the struct's names, and was checked where
// it was stored there.
static void pwBoundHolds(INode *val, INode *type, PathSet *holds) {
    if (!lifeVirtBoundSeen)
        return;
    Name *bound = lifeVirtBound(type);
    if (bound == NULL || !pathLoans || val == NULL || !isExpNode(val))
        return;
    if (val->tag == CastTag && iexpGetTypeDcl(((CastNode *)val)->exp)->tag != VirtRefTag) {
        uint32_t loan = loanNotBoundIn(pwSig, holds, bound);
        if (loan)
            loanNotBound(val, loan, bound);
        return;
    }
    while (val->tag == CastTag)
        val = ((CastNode *)val)->exp;
    VarDclNode *var = pwNamedVar(val);
    if (var && var->scope == 1 && !lifeVirtOutlives(pwSig, var->vtype, bound))
        errorMsgNode(val, ErrorLifetimeBound,
            "A virtual reference bounded by '%s' points at a value whose borrows all last '%s', but '%s' promises only that what it points at lasts its own bound, or, with none, its own lifetime, which is not ordered at least as long by a 'where' clause or by what the signature's types imply.",
            &bound->namestr, &bound->namestr, &var->namesym->namestr);
}

// A value carrying 'stored' goes where a reference holding 'refholds' points,
// at 'node': what a borrowed parameter points at holds only the lifetimes its
// type names there, so a borrow the caller lent of another lifetime, not
// ordered longer by the 'where' clause or what the types imply, may not go
// in it ('how',
// LoanEscapeStore or LoanEscapeCall); 'beyond' when it may land past where
// the reference points; 'landing' the slots of the field of a struct
// declaring lifetimes it lands in, 0 where that is not known. Where the
// function names no lifetimes, every borrow in its signature is the one
// unnamed lifetime, a name like any other, so this is the same check: what a
// parameter points at holding no borrow but ''static' ones takes none the
// caller lent, and a caller hands it only a global's loans (pwCallStores). 'byparm' when the reference is a parameter or a path
// of field steps from one (pwByParm of the variable at its root); a local
// holding a call's result, or a copy of a parameter, is not.
static int pwIsParm(VarDclNode *var);

// Is this variable a parameter that keeps the value the caller gave it? One
// that may be assigned ('var') may hold a call's result from there on.
static int pwByParm(VarDclNode *var) {
    return pwIsParm(var) && !(var->perm && (permGetFlags(var->perm) & MayWrite));
}

static void pwStoreApart(INode *node, PathSet *refholds, int beyond, uint32_t landing, PathSet *stored, int how,
        int byparm, int readsnothing) {
    VarDclNode *through;
    pwNoteReach(stored, PwReachStored);
    // A node of an arena a caller keeps takes no other parameter's borrow where
    // the arena was reached through a struct's field, whatever the function
    // names: the arena's finalizers may read it after the caller's value is
    // gone. Only what the arena itself was lent is checked here.
    if (loanArenaNodeBarred(refholds, byparm, readsnothing)) {
        uint32_t foreign = loanArenaApart(stored, refholds, NULL, &through);
        if (foreign)
            loanApart(node, foreign, through, how);
        return;
    }
    // Named or elided, one path: an elided borrow is the signature's unnamed
    // lifetime, a name like any other (lifetime.h)
    uint32_t apart = loanStoredApart(pwSig, stored, refholds, beyond, landing, &through);
    if (apart)
        loanApart(node, apart, through, how);
}

// Does a value of this type hold a raw pointer, by value or through an owning
// reference (not through a borrowed one, whose loans are its own)? 'depth'
// bounds a type reaching itself through an owning reference.
static int pwReachesPtr(INode *type, int depth) {
    if (type == NULL || depth > 8)
        return 0;
    switch (type->tag) {
    case NameUseTag:
        return isTypeNode(type) ? pwReachesPtr(itypeGetTypeDcl(type), depth) : 0;
    case AliasDclTag:
        return pwReachesPtr(((AliasDclNode *)type)->target, depth);
    case PtrTag:
        return 1;
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        return itypeGetTypeDcl(((RefNode *)type)->region) == borrowRef ? 0
            : pwReachesPtr(((RefNode *)type)->vtexp, depth + 1);
    case ArrayTag:
        return pwReachesPtr(arrayElemType(type), depth);
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (pwReachesPtr(*nodesp, depth))
                return 1;
        }
        return 0;
    }
    case StructTag: {
        StructNode *strnode = (StructNode *)type;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            if (pwReachesPtr(((IExpNode *)*nodesp)->vtype, depth + 1))
                return 1;
        }
        if (strnode->derived) {
            for (nodesFor(strnode->derived, cnt, nodesp)) {
                if (pwReachesPtr(*nodesp, depth + 1))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

// A value carrying 'holds' put at 'node' into a place of type 'type' (the
// field 'field', where it is one): where that type holds borrows but only
// ''static' ones (a '&'static' field, a struct or an Option holding one), the
// value may carry only loans rooted at a global. A ''static' borrow lends
// nothing (itypeCarriesEndingBorrow): what a signature says such a value
// carries, and so every place it may go after, takes it to hold no borrow
// that ends, which holds only if every place that builds or changes one
// gives it none. Returns 'holds' without what was refused, so a construction
// around it, or a store of it, does not report it again.
//
// A raw pointer reached by value is no ''static' borrow: the loans its value
// carries are its own, of whatever it was made from, so a type reaching one
// is not asked (pwReachesPtr); its ''static' fields are, where each is given
// a value.
static PathSet *pwStaticOnly(INode *node, INode *type, Name *strname, Name *field, PathSet *holds) {
    if (!pathLoans || holds == NULL || !itypeCarriesBorrow(type) || itypeCarriesEndingBorrow(type)
            || pwReachesPtr(type, 0))
        return holds;
    uint32_t loan = loanNotGlobalIn(holds);
    if (!loan)
        return holds;
    loanNotGlobalStatic(node, loan, strname, field);
    PathSet *kept = holds;
    for (uint32_t k = 0; k < holds->cnt; ++k) {
        if (!loanIsGlobal(loanOf(holds->ids[k])))
            kept = pathSetWithout(kept, holds->ids[k]);
    }
    return kept;
}

// pwStaticOnly for a store at 'lval', naming the field it ends at, and the
// struct it is a field of, where it is one
static PathSet *pwStoreStatic(INode *lval, PathSet *holds) {
    Name *field = NULL;
    Name *strname = NULL;
    if (lval->tag == FldAccessTag && ((FnCallNode *)lval)->methfld->tag != ULitTag) {
        field = ((NameUseNode *)((FnCallNode *)lval)->methfld)->namesym;
        INode *owner = iexpGetTypeDcl(((FnCallNode *)lval)->objfn);
        if (owner && (owner->tag == RefTag || owner->tag == VirtRefTag))
            owner = itypeGetTypeDcl(((RefNode *)owner)->vtexp);
        if (owner && owner->tag == StructTag)
            strname = ((StructNode *)owner)->namesym;
    }
    return pwStaticOnly(lval, ((IExpNode *)lval)->vtype, strname, field, holds);
}

// A value carrying 'holds' is stored at 'lval', the place 'pl': where that
// place may outlive the function, the value may carry no borrow of the
// function's own storage; where it is rooted at a global, which outlives
// every caller too, no borrow the caller lent (a caller loan: what a
// borrowed parameter points at, or what it holds, read through '*x' or
// carried inside a value); where it is reached through a reference, no
// borrow of a lifetime that place does not hold; and where its type holds
// only ''static' borrows, only a global's (pwStaticOnly, reported only where
// none of those was: each report is once a node). Returns 'holds' without
// what pwStaticOnly refused.
static PathSet *pwStoreEscapes(INode *lval, Place *pl, PathSet *holds, INode *rval) {
    if (!pathLoans)
        return holds;
    uint32_t local = loanLocalIn(holds);
    VarDclNode *root = pathVars[pl->var].var;
    uint32_t caller;
    if (local && pwPlaceOutlives(pl))
        loanEscape(lval, local, LoanEscapeStore);
    else if ((root->scope == 0 || (root->flags & FlagStatic)) && (caller = loanNotGlobalIn(holds)))
        loanEscape(lval, caller, LoanEscapeStore);
    else if (pl->deref) {
        // A borrow of part of what the reference points at, stored in what it
        // points at: the caller's value would hold a borrow of its own
        // storage, which the caller may change or move after the call
        uint32_t own = pwPlaceOutlives(pl) ? loanNamedThroughIn(holds, pl->var) : 0;
        if (own)
            loanSelfStore(lval, own, pl, LoanEscapeStore);
        // The node stored into: the object the stored-into place lies in. Its
        // type may be one whose death reads no borrow; an unseen type (none
        // found here) answers 'reads' (readsnothing = 0)
        INode *ctype = NULL;
        if (lval->tag == FldAccessTag)
            ctype = iexpGetTypeDcl(((FnCallNode *)lval)->objfn);
        else if (lval->tag == DerefTag)
            ctype = iexpGetTypeDcl(lval);
        if (ctype && (ctype->tag == RefTag || ctype->tag == VirtRefTag))
            ctype = itypeGetTypeDcl(((RefNode *)ctype)->vtexp);
        pwStoreApart(lval, pathVars[pl->var].holds, pl->far,
            pl->slotted && !pl->far ? pl->slots : 0, holds, LoanEscapeStore, pwByParm(pathVars[pl->var].var),
            ctype && !itypeDropReadsBorrow(ctype));
        if (lval->tag == DerefTag)
            pwBoundHolds(rval, ((IExpNode *)lval)->vtype, holds);
    }
    if (pwPlaceOutlives(pl))
        pwHiddenLeaves(lval, holds, ((IExpNode *)lval)->vtype, LoanEscapeStore);
    return pwStoreStatic(lval, holds);
}

// What a value carrying 'holds' adds to the root of the place 'pl' it is
// stored into: the slot's tag of the field it lands in, of a struct declaring
// lifetimes, where it holds one slot; else no tag, but where the store
// replaces the whole of what the root is or points at, whose type the
// value's tags are of
static PathSet *pwStoreTagged(Place *pl, PathSet *holds) {
    if (pl->slotted) {
        uint32_t slots = pl->slots;
        uint32_t tag = 0;
        if (slots && !(slots & (slots - 1))) {
            while (!(slots & (1u << tag)))
                ++tag;
            ++tag;
        }
        return tag ? pathSetRemake(holds, RemakeTagged, tag, 0) : pathSetUntagged(holds);
    }
    return pl->nsteps > 0 || pl->far ? pathSetUntagged(holds) : holds;
}

// The signature of the function a call calls, where it names lifetimes, which
// the call is checked against (lifetime.h); else NULL, every borrow in it
// sharing one lifetime
static FnSigNode *pwNamedSig(FnCallNode *call) {
    FnSigNode *sig = (FnSigNode *)iexpGetDerefTypeDcl(call->objfn);
    return sig->tag == FnSigTag && sig->lifenamed ? sig : NULL;
}

// May a value of this type hold a closure, and so call it? Asked to drop what a
// blind loan is held for: a type it cannot see into (a trait object, a type
// parameter, an open trait, one too deep) may
static int pwHoldsClosure(INode *type, int depth) {
    type = type ? itypeGetTypeDcl(type) : NULL;
    if (type == NULL || depth > 6)
        return 1;
    INode **nodesp;
    uint32_t cnt;
    switch (type->tag) {
    case IntNbrTag:
    case UintNbrTag:
    case FloatNbrTag:
    case VoidTag:
    case FnSigTag:
    case EnumTag:   // the tag of an enum, as 'Option' and 'Result' are
        return 0;
    case RefTag:
    case ArrayRefTag:
        return pwHoldsClosure(((RefNode *)type)->vtexp, depth + 1);
    case PtrTag:
        return pwHoldsClosure(((StarNode *)type)->vtexp, depth + 1);
    case ArrayTag:
        return pwHoldsClosure(arrayElemType(type), depth + 1);
    case TTupleTag:
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (pwHoldsClosure(*nodesp, depth + 1))
                return 1;
        }
        return 0;
    case StructTag: {
        StructNode *strnode = (StructNode *)type;
        if (closureOfStruct(type) || ((strnode->flags & TraitType) && !strnode->derived))
            return 1;
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            if (pwHoldsClosure(((IExpNode *)*nodesp)->vtype, depth + 1))
                return 1;
        }
        if (strnode->derived) {
            for (nodesFor(strnode->derived, cnt, nodesp)) {
                if (pwHoldsClosure(*nodesp, depth + 1))
                    return 1;
            }
        }
        // A collection holds its elements behind raw pointers, which its type
        // arguments name
        if (strnode->instargs) {
            for (nodesFor(strnode->instargs, cnt, nodesp)) {
                if (isTypeNode(*nodesp) && pwHoldsClosure(*nodesp, depth + 1))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 1;
    }
}

// What a value of the type 'wanted' -- a call's result, or what a writable
// argument points at -- may carry of 'carried', what the argument at 'i'
// carries (lifeCarry): all of it, where its parameter's own lifetime flows to
// one 'wanted' holds, as in a signature naming none; only what the argument's
// reference points at holds, where only that does -- its far loans, not a
// near one, which is exactly where the argument points (the borrow it is
// written as, a caller loan of what a parameter points at, a local a
// variable it is held in borrows): each reference layer's lifetime governs
// only what is read through it; and of a struct declaring lifetimes, only
// what the slots whose lifetimes flow there hold, and what has no tag.
static PathSet *pwArgCarries(FnSigNode *sig, uint32_t i, INode *wanted, PathSet *carried) {
    // A blind loan (LoanBlind) is given out only by calling its closure, which
    // says it lends nothing of it: a value holding none cannot have it. Where
    // none is carried the type is not asked about, which walks its fields
    if (carried && wanted && pathSetRemake(carried, RemakeSighted, 0, 0) != carried
            && !pwHoldsClosure(wanted, 0))
        carried = pathSetRemake(carried, RemakeSighted, 0, 0);
    if (carried == NULL || sig == NULL || i >= sig->parms->used)
        return carried;
    INode *parmtype = ((IExpNode *)nodesGet(sig->parms, i))->vtype;
    uint32_t slots;
    switch (lifeCarry(sig, parmtype, wanted, &slots)) {
    case LifeCarryWhole:
        return carried;
    case LifeCarryHeld:
        if (lifeIsOwnBorrow(parmtype))
            return pathSetRemake(carried, RemakePointees, 0, slots);
        return pathSetUntagged(pathSetSlots(carried, slots));
    default:
        return NULL;
    }
}

// pwArgCarries, where 'globalonly' says the value it goes into holds no
// borrow but ''static' ones (itypeCarriesEndingBorrow): a ''static' borrow
// lends nothing of the caller's, of a local or of what a reference points at,
// whatever the signature names, so only the loans rooted at a global go there
// (loanOfGlobal)
static PathSet *pwArgCarriesTo(FnSigNode *sig, uint32_t i, INode *wanted, PathSet *carried, int globalonly) {
    PathSet *set = pwArgCarries(sig, i, wanted, carried);
    if (!globalonly || set == NULL)
        return set;
    PathSet *kept = set;
    for (uint32_t k = 0; k < set->cnt; ++k) {
        if (!loanOfGlobal(loanOf(set->ids[k])))
            kept = pathSetWithout(kept, set->ids[k]);
    }
    return kept;
}

// pwArgCarriesTo for a call's result: where the result is a generic's instance whose type
// parameters are slots, the loans the argument carries are tagged with the slots whose
// lifetimes they may be held in by the signature (lifeCarrySlots); a result that tells its
// slots apart by no name carries them untagged, as anywhere
static PathSet *pwArgCarriesResult(FnSigNode *sig, uint32_t i, INode *wanted, PathSet *carried, int globalonly) {
    PathSet *set = pwArgCarriesTo(sig, i, wanted, carried, globalonly);
    if (set == NULL || sig == NULL || i >= sig->parms->used || wanted == NULL || !lifeTpSlotted(wanted))
        return set;
    uint32_t slots = lifeCarrySlots(sig, ((IExpNode *)nodesGet(sig->parms, i))->vtype, wanted);
    if (slots == LifeAllSlots)
        return pathSetUntagged(set);
    PathSet *tagged = NULL;
    for (uint32_t k = 0; k < LifeMaxSlots; ++k) {
        if (slots & (1u << k))
            tagged = pathSetUnion(tagged, pathSetRemake(set, RemakeTagged, k + 1, 0));
    }
    return tagged;
}

// Clear the tags of what a holder holds, and of what each holder its
// reference points at whole holds: a call may move a borrow between the slots
// of the struct it points at, where its signature does not name them apart
// (lifeSlotsApart), so no slot's loans are known apart there any more
static void pwUntagHolder(uint32_t var) {
    PathVar *pv = &pathVars[var];
    if (!pv->holder)
        return;
    PathSet *held = pv->holds;
    if (pathSetTagged(held))
        pathSetFacts(var, pathSetUntagged(held), pv->pending);
    if (held == NULL)
        return;
    for (uint32_t i = 0; i < held->cnt; ++i) {
        if (held->ids[i] & LoanFar)
            continue;
        uint32_t loan = loanOf(held->ids[i]);
        PathVar *rv = &pathVars[loanRoot(loan)];
        if (rv->holder && loanWhole(loan) && pathSetTagged(rv->holds))
            pathSetFacts(loanRoot(loan), pathSetUntagged(rv->holds), rv->pending);
    }
}

// Where a store through the argument 'ref' lands, keyed as pwPlace keys it,
// found from the node alone (the argument is walked already): for a borrow
// ('&mut outer', '&mut h.list', '&mut *r'), the root of what it borrows; for
// a reference read from a place ('r', 'h.r'), what it points at; for a value
// that is no borrowed reference ('w', 'h.w'), the place it is read from,
// where its own borrows start. Fills in the root variable, 'deref', 'far',
// 'owned' and 'referent' of 'pl' as pwPlace would; returns 0 for nothing the
// walk tracks.
static int pwStoreTarget(INode *ref, Place *pl) {
    while (ref->tag == CastTag && !(ref->flags & FlagConvert))
        ref = ((CastNode *)ref)->exp;
    ref = reshapeUnborrow(ref);
    memset(pl, 0, sizeof(Place));
    INode *place = ref;
    // The reference through which the store lands nearest it, and whether it
    // was read from a variable itself
    INode *through = ref;
    if (ref->tag == BorrowTag || ref->tag == ArrayBorrowTag) {
        place = ((RefNode *)ref)->vtexp;
        through = NULL;
    }
    else if (!pwIsBorrowed(iexpGetTypeDcl(ref)))
        through = NULL;
    while (1) {
        place = reshapeUnborrow(place);
        VarDclNode *var = pwNamedVar(place);
        if (var) {
            pl->var = pathVar(var);
            pl->deref = through != NULL;
            if (through == place)
                pl->referent = ((RefNode *)iexpGetTypeDcl(place))->vtexp;
            return 1;
        }
        INode *refexp;
        switch (place->tag) {
        case CastTag:
            if (place->flags & FlagConvert)
                return 0;
            place = ((CastNode *)place)->exp;
            continue;
        case FldAccessTag:
        case ArrIndexTag:
            // A virtual reference, a reference to an array and a slice are
            // reached through with no dereference injected
            refexp = ((FnCallNode *)place)->objfn;
            break;
        case DerefTag:
            refexp = ((StarNode *)place)->vtexp;
            break;
        default:
            return 0;
        }
        refexp = reshapeUnborrow(refexp);
        INode *reftype = iexpGetTypeDcl(refexp);
        if (pwIsBorrowed(reftype)) {
            // Another reference, read through to reach that one: further on
            if (through == NULL)
                through = refexp;
            else
                pl->far = 1;
        }
        else if (place->tag == DerefTag && reftype->tag == RefTag && pwMayAlias(reftype) && through == NULL)
            pl->owned = 1;
        place = refexp;
    }
}

// The borrow an argument is, where one is written or lent there: a borrow, or
// an owner lent by a recast (pwOwnedLent), the site its loan is keyed by
static INode *pwLendSite(INode *arg) {
    while (1) {
        if (arg->tag == BorrowTag || arg->tag == ArrayBorrowTag)
            return arg;
        // A reference passed by its name, which the call reborrows ('f(a)' for 'a: &mut L'): the
        // reborrow the loan is made of, typed as the one written out ('&mut *a') is
        if (loanAt(arg) && pwIsBorrowed(iexpGetTypeDcl(arg)))
            return arg;
        if (arg->tag != CastTag || (arg->flags & FlagConvert))
            return NULL;
        if (pwIsOwnedLent((CastNode *)arg))
            return arg;
        arg = ((CastNode *)arg)->exp;
    }
}

// A call handed a writable borrow of a place that can hold a borrow --
// 'l.push(x)', 'stash(&mut outer, v)', 'fill(r, v)' for 'r &mut Option[&T]'
// -- may store there anything its other arguments carry: every borrow in an
// unannotated signature shares one lifetime (mem-lifetimes.html), and with
// lifetimes named, what may be held where that parameter points
// (pwArgCarries), with no slot's tag, since which field it lands in is not
// known. Into a place of the function's own, that is no error: the place now
// holds those loans, and is refused where it is used after one's source ends,
// as a store there written out is. And it may store
// through every writable borrow it reaches from there, at any depth
// (itypeWritableBorrowDepth): through the '&mut &R' that '&mut p' points at
// ('**x = v'), through a struct's '&mut' field ('*h.r = v'), or through one a
// by-value argument holds ('st(w, v)', 'w' a struct holding a '&mut'). So
// the places it may land in, from the nearest to the furthest, are checked
// as a store's are, and their holders hold those loans from here on.
// 'argsets' is what each argument carries; 'recvpl' the place of a receiver
// taken by reference, or NULL.
// The same path, written the same way: a variable, or a field or dereference
// of one, with a reborrow ('&mut *r') or a plain cast no different from what
// it is made of. A path is a name for a place, and what a name holds is the
// same wherever it is read inside one expression that assigns nothing, which
// is all pwStoredOnlyBy admits; a local copy of it is another path, which may
// hold what the path held before it was assigned.
static INode *pwPathCore(INode *n) {
    while (1) {
        if (n->tag == CastTag && !(n->flags & FlagConvert))
            n = ((CastNode *)n)->exp;
        else if (n->tag == BorrowTag && ((RefNode *)n)->vtexp->tag == DerefTag)
            n = ((RefNode *)n)->vtexp;
        else if (n->tag == DerefTag && pwIsBorrowed(iexpGetTypeDcl(((StarNode *)n)->vtexp)))
            n = ((StarNode *)n)->vtexp;
        else
            return n;
    }
}

static int pwPurePath(INode *n) {
    n = pwPathCore(n);
    if (pwNamedVar(n))
        return 1;
    if (n->tag == FldAccessTag)
        return pwPurePath(((FnCallNode *)n)->objfn);
    return n->tag == DerefTag && pwPurePath(((StarNode *)n)->vtexp);
}

static int pwSamePath(INode *a, INode *b) {
    a = pwPathCore(a);
    b = pwPathCore(b);
    VarDclNode *va = pwNamedVar(a);
    if (va)
        return va == pwNamedVar(b);
    if (a->tag != b->tag || a->tag != FldAccessTag)
        return 0;
    FnCallNode *fa = (FnCallNode *)a, *fb = (FnCallNode *)b;
    if (fa->methfld->tag != fb->methfld->tag)
        return 0;
    if (fa->methfld->tag == ULitTag) {
        if (((ULitNode *)fa->methfld)->uintlit != ((ULitNode *)fb->methfld)->uintlit)
            return 0;
    }
    else if (fa->methfld->tag != NameUseTag
            || ((NameUseNode *)fa->methfld)->namesym != ((NameUseNode *)fb->methfld)->namesym)
        return 0;
    return pwSamePath(fa->objfn, fb->objfn);
}

// Is every borrow a value carries the one 'recv' is reached by, that same
// path? What is read as a whole path, or built from such by a struct
// literal, with nothing between that assigns or calls, holds what the path
// held when the receiver was taken, so it belongs to the arena the receiver
// points at: a reference to the arena stored in it (Bug 48's exception
// where a path names the arena, as 'home' does in an arena's own values'
// finalizers). A copy kept in another variable, a call's result, a block, any
// other arena's path is none of these.
static int pwStoredOnlyBy(INode *val, INode *recv) {
    val = pwPathCore(val);
    if (pwSamePath(val, recv))
        return 1;
    INode *type = iexpGetTypeDcl(val);
    switch (val->tag) {
    case ULitTag:
    case FLitTag:
    case NullLitTag:
        return 1;
    case TypeLitTag:
    {
        INode **nodesp;
        uint32_t cnt;
        if (((FnCallNode *)val)->args == NULL)
            return 1;
        for (nodesFor(((FnCallNode *)val)->args, cnt, nodesp)) {
            INode *elem = (*nodesp)->tag == NamedValTag ? ((NamedValNode *)*nodesp)->val : *nodesp;
            if (!pwStoredOnlyBy(elem, recv))
                return 0;
        }
        return 1;
    }
    case FnCallTag:
    {
        // an operator of a number: pure, and no borrow in it
        if (itypeCarriesBorrow(type))
            return 0;
        FnCallNode *fc = (FnCallNode *)val;
        INode *fn = isNameUseNode(fc->objfn) ? ((NameUseNode *)fc->objfn)->dclnode : NULL;
        if (fn == NULL || fn->tag != FnDclTag || ((FnDclNode *)fn)->value == NULL
                || ((FnDclNode *)fn)->value->tag != IntrinsicTag)
            return 0;
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(fc->args, cnt, nodesp)) {
            if (!pwStoredOnlyBy(*nodesp, recv))
                return 0;
        }
        return 1;
    }
    default:
        // a variable or a field read that holds no borrow
        return !itypeCarriesBorrow(type) && pwPurePath(val);
    }
}

static PathSet *pwPartsStore(INode *node, INode **parts, PathSet **argsets, uint32_t nargs, FnSigNode *sig,
    FnDclNode *arenameth, int arenacall, Place *recvpl, int how);
static PathSet *pwReachShared(FnCallNode *call, uint32_t argi, INode *parmtype, INode *wanted, PathSet *carried,
    int covered, uint32_t store, PathSet *result, INode **narrows);
static PathSet *pwReachCaptured(FnCallNode *call, INode *wanted, PathSet *carried, uint32_t store, PathSet *result);

// What a call stores that is borrowed through a shared owner, kept until the call has been
// asked what it may reshape: stored as returned, what it hands out is not asked of the call
// itself
typedef struct PwStoreMark {
    PathSet *holds;
    PathSet *refholds;      // the argument's own loans, where the store's place is not found
    int beyond;
    int found;              // else the place's variable, and how far past it (pwStoreInto)
    uint32_t var;
    int from;
    int to;
} PwStoreMark;
static PwStoreMark *pwStoreMarks = NULL;
static uint32_t npwStoreMarks = 0;
static uint32_t pwStoreMarksCap = 0;

static void pwStoreMarkAdd(PwStoreMark mark) {
    if (npwStoreMarks == pwStoreMarksCap)
        pwStoreMarks = (PwStoreMark *)pathGrow(pwStoreMarks, &pwStoreMarksCap, sizeof(PwStoreMark));
    pwStoreMarks[npwStoreMarks++] = mark;
}

static void pwStoreMarksApply() {
    for (uint32_t i = 0; i < npwStoreMarks; ++i) {
        PwStoreMark *mark = &pwStoreMarks[i];
        if (mark->found)
            pwStoreInto(mark->var, mark->from, mark->to, mark->holds);
        else
            pwStoreLands(mark->refholds, mark->beyond, mark->holds, 0);
    }
    npwStoreMarks = 0;
}

// What the argument at 'i' reaches past a shared owner, which a store into the argument at
// 'at' may hand out: marked as what the result may borrow is (pwReachShared), added to
// 'reached'. 'wanted' is what the place stored into holds, by the signature 'callsig', and
// 'into' what the argument at 'i' carries there. 'narrows' is set to the trait where what
// the argument gives the place is held as a downcast's value is (pwReachShared)
static PathSet *pwStoreReach(FnCallNode *call, uint32_t at, uint32_t i, FnSigNode *callsig, INode *wanted,
        PathSet *into, PathSet *reached, INode **narrows) {
    if (i >= callsig->parms->used)
        return reached;
    // An arena's method lends what never moves
    if (i == 0 && pwMethod(call)) {
        INode *recvtype = iexpGetTypeDcl(nodesGet(call->args, 0));
        INode *container = recvtype->tag == RefTag ? itypeGetTypeDcl(((RefNode *)recvtype)->vtexp) : NULL;
        uint8_t lends = container && container->tag == StructTag ? ((StructNode *)container)->lends : LendsLoaned;
        INode *stored = itypeGetTypeDcl(wanted);
        if (lends == LendsNoLoanMut || (lends == LendsNoLoanRead && stored->tag == RefTag
                && !(permGetFlags(((RefNode *)stored)->perm) & MayWrite)))
            return reached;
    }
    // Nothing is covered: no lending of the argument marks it for a store
    return pwReachShared(call, i, iexpGetTypeDcl(nodesGet(callsig->parms, i)), wanted, into, 0, at + 1, reached,
        narrows);
}

// A closure's body may store a borrow it holds into another it holds, a capture
// written through ('*o = Some(&(*c)[0])'): a call hands the closure's captures
// to its body as it hands arguments, but the receiver is the only argument a
// call without one has, so pwPartsStore finds no other argument to ask. Here
// the captures are the arguments: each capture that is a writable way to
// something holding a borrow (one of the closure's far loans, as
// pwReachCaptured reads them) is a place the other captures' loans may be
// stored in, asked as an unplaced argument's write is (pwPartsStore). 'recv'
// is what the receiver carries: the closure's own loan, near, and every loan it
// holds, far. Returns the loans stored, or NULL
static PathSet *pwClosureStores(FnCallNode *call, PathSet *recv) {
    FnDclNode *meth = pwMethod(call);
    if (meth == NULL || !meth->closure || recv == NULL)
        return NULL;
    PathSet *stored = NULL;
    for (uint32_t i = 0; i < recv->cnt; ++i) {
        if (!(recv->ids[i] & LoanFar))
            continue;
        uint32_t base = loanOf(recv->ids[i]);
        INode *held = loanSiteType(base);
        if (held == NULL || held->tag != RefTag || !pwIsBorrowed(held)
                || !(permGetFlags(((RefNode *)held)->perm) & MayWrite))
            continue;
        int depth = itypeWritableBorrowDepth(held, 3);
        if (depth == 0)
            continue;
        INode *referent = itypeGetTypeDcl(((RefNode *)held)->vtexp);
        // A place whose type holds no borrow and leads to none takes only a global's loans
        if (depth == 1 && (referent == NULL || !itypeCarriesEndingBorrow(referent)))
            continue;
        // What the other captures hold: the body may store what it reads
        // through any of them, so each loan is both near and far
        PathSet *others = NULL;
        for (uint32_t j = 0; j < recv->cnt; ++j) {
            if ((recv->ids[j] & LoanFar) && loanOf(recv->ids[j]) != base)
                others = pathSetAdd(others, recv->ids[j]);
        }
        if (others == NULL)
            continue;
        others = pathSetUntagged(pathSetUnsure(others));
        PathSet *places = pathSetAdd(NULL, base);
        stored = pathSetUnion(stored, others);
        int beyond = depth > 1;
        // That one capture's loans may be stored where another reaches past
        // this function is reported once, where the closure is made
        // (pwJoinStores asks the captures as parts, the same pairs): a second
        // report here would name the same hole again, at the call. What the
        // literal cannot say is here: the store lands in a place, which holds
        // what it was given from then on
        pwNoteReach(others, PwReachStored);
        pwStoreLands(places, beyond, others, 0);
        // What the body may hand out of a capture that points past a shared
        // owner into the place (a borrow into a list's element), marked for the
        // shape check as a store through an argument is (pwStoreReach), kept
        // until the call has been asked what it may reshape
        PathSet *reached = pwReachCaptured(call, referent, recv, 1, NULL);
        reached = pathSetUntagged(pathSetUnsure(reached));
        if (reached)
            pwStoreMarkAdd((PwStoreMark){ reached, places, beyond, 0, 0, 0, 0 });
    }
    return stored;
}

// Returns every loan the call may have stored in a place, which it hands out
// as it does what it returns (pwCall), or NULL
static PathSet *pwCallStores(FnCallNode *call, PathSet **argsets, Place *recvpl) {
    // One argument is enough: the callee may store its borrow in what it
    // borrows (pwSelfStored)
    if (call->args == NULL || call->args->used < 1)
        return NULL;
    FnSigNode *sig = pwNamedSig(call);
    // A method of an arena ('NoLoanMut'): what it is handed by value is stored
    // in the arena wherever the arena was reached; a free function handed a
    // '&mut Arena' is checked in its own body (Bug 51)
    FnDclNode *arenameth = pwMethod(call);
    // ...and then the arena is the only place the call stores into: the values
    // it is handed are what is stored, not places for the receiver's loans
    int arenacall = 0;
    if (arenameth) {
        INode *rt = iexpGetTypeDcl(nodesGet(call->args, 0));
        arenacall = pwIsBorrowed(rt) && rt->tag == RefTag && (permGetFlags(((RefNode *)rt)->perm) & MayWrite)
            && pwIsNoLoanMut(((RefNode *)rt)->vtexp);
    }
    PathSet *stored = pwPartsStore((INode *)call, &nodesGet(call->args, 0), argsets, call->args->used, sig, arenameth,
        arenacall, recvpl, LoanEscapeCall);
    return pathSetUnion(stored, pwClosureStores(call, argsets[0]));
}

// How many borrows past the argument 'arg' the callee may store through it, from
// what a writable borrow points at or from a value's own borrows: past three,
// every place reached is as far as the walk tells apart. 'parmtype' is the
// parameter it is handed to, or NULL
static int pwStoreDepth(INode *arg, INode *parmtype) {
    INode *argtype = iexpGetTypeDcl(arg);
    int depth = itypeWritableBorrowDepth(argtype, 3);
    // A closure's capture, the borrow the compiler made of a variable its
    // body names, written as the argument: its own type is a plain
    // read-only borrow, though the body writes through a '&mut' the
    // variable holds (the field it lands in is marked, itype.c)
    if (depth == 0 && pwIsBorrowed(argtype) && argtype->tag == RefTag && arg->tag == BorrowTag
            && ((RefNode *)arg)->capture) {
        int inner = itypeWritableBorrowDepth(((RefNode *)argtype)->vtexp, 2);
        depth = inner ? 1 + inner : 0;
    }
    // A writable borrow handed to a parameter declared read-only is read
    // only by the callee: it stores nothing through it (a '&mut' key
    // given to an index's '&'-typed key). Only where nothing in the
    // pointee can change through a shared view (a lock, an atomic, a
    // writable reference inside: itypeMayMutateShared)
    if (depth && parmtype && parmtype->tag == RefTag
            && !(permGetFlags(((RefNode *)parmtype)->perm) & MayWrite)
            && !permIsLock(((RefNode *)parmtype)->perm)
            && !itypeMayMutateShared(((RefNode *)parmtype)->vtexp, 8)) {
        int pdepth = itypeWritableBorrowDepth(parmtype, 3);
        if (pdepth < depth)
            depth = pdepth;
    }
    return depth;
}

// What of 'carried', what the argument at 'at' carries, the callee may store in
// what that same argument borrows: 'link(&mut c)' may leave '&mut c' in 'c',
// which then holds a loan of itself. Only the borrows the argument hands over
// (its near loans: what it already holds is there), only where a type borrowed
// there may hold a borrow of itself (itypeHandsSelfBorrow), and only where the
// callee's body may put one there: the parameter's own lifetime flows to one its
// pointee holds, or one name ties them, as loanStoredApart asks of that body
// ('callsig' is the signature called, whether or not it names lifetimes, which
// 'sig' says). A borrow of an arena is not asked: what is stored in an arena's
// node is the arena's own. A borrow of a part of the value, stored in it, is
// refused in the callee's body (ErrorSelfStore); the whole borrow it was given
// is not, so its caller holds the loan.
static PathSet *pwSelfStored(FnSigNode *callsig, FnSigNode *sig, uint32_t at, INode *argtype, PathSet *carried,
        int globalonly) {
    if (carried == NULL || callsig == NULL || at >= callsig->parms->used || !itypeHandsSelfBorrow(argtype))
        return NULL;
    PathSet *near = carried;
    for (uint32_t k = 0; k < carried->cnt; ++k) {
        INode *roottype = iexpGetTypeDcl((INode *)pathVars[loanRoot(loanOf(carried->ids[k]))].var);
        if (pwIsBorrowed(roottype) && roottype->tag == RefTag)
            roottype = ((RefNode *)roottype)->vtexp;
        if ((carried->ids[k] & LoanFar) || pwIsNoLoanMut(roottype))
            near = pathSetWithout(near, carried->ids[k]);
    }
    INode *parmtype = ((IExpNode *)nodesGet(callsig->parms, at))->vtype;
    INode *pointee = lifePointee(parmtype);
    if (!lifeIsOwnBorrow(parmtype))
        near = pwArgCarriesTo(sig, at, pointee, near, globalonly);
    else if (lifePartFlowsSlots(callsig, parmtype, LifePartOwn, pointee, LifeAllSlots, 0)
            || (loanSameOwnName(parmtype, parmtype) && lifeHolds(pointee, NULL)))
        near = pwArgCarriesTo(NULL, at, pointee, near, globalonly);
    else
        return NULL;
    return near && near->cnt ? near : NULL;
}

// The question a call asks of its arguments (pwCallStores), asked of any parts
// that are made one value or that one value holds: 'parts' are the
// expressions, 'argsets' what each carries. A part that is a writable way to
// something that can hold a borrow may store there what the other parts carry,
// so wherever the borrows meet in one value is where the unannotated rule is
// asked (every borrow in an unannotated signature, or in one struct, shares
// one lifetime). 'how' is how the report is worded: LoanEscapeCall for a
// call's arguments, LoanEscapeJoin for a literal or a field assigned on a
// local aggregate (pwJoinStores); 'node' is where it lands.
static PathSet *pwPartsStore(INode *node, INode **parts, PathSet **argsets, uint32_t nargs, FnSigNode *sig,
        FnDclNode *arenameth, int arenacall, Place *recvpl, int how) {
    PathSet *stored = NULL;
    for (uint32_t at = 0; at < nargs; ++at) {
        if (arenacall && at > 0)
            break;
        INode *arg = parts[at];
        // A part of one value carrying no borrow at all (a fresh empty list,
        // 'None') reaches nothing: there is no place it could store into
        if (how == LoanEscapeJoin && (argsets[at] == NULL || argsets[at]->cnt == 0))
            continue;
        INode *argtype = iexpGetTypeDcl(arg);
        int isref = pwIsBorrowed(argtype);
        INode *storedin = isref ? ((RefNode *)argtype)->vtexp : argtype;
        // An arena ('NoLoanMut') holds borrows through raw memory its type does
        // not show, so a writable borrow of one is a place a borrow is stored
        // in, whatever its fields (Bug 51). This is the one condition that
        // decides it, and where Bug 48's exception for a store whose loan and
        // place come from one parameter would be admitted (see 'arenaplace'
        // below).
        int arenaplace = at == 0 && arenameth && isref && argtype->tag == RefTag
            && (permGetFlags(((RefNode *)argtype)->perm) & MayWrite) && pwIsNoLoanMut(storedin);
        // A free function handed 'ar: &'a mut Arena' and something else of
        // ''a' may store that in a node of the arena (loanStoredApart lets it,
        // the body having no say over who else reaches the node): at this
        // call it is a store into the arena, so the arena's death is checked
        // against it
        INode *parmtype = sig && at < sig->parms->used ? ((IExpNode *)nodesGet(sig->parms, at))->vtype : NULL;
        int depth = pwStoreDepth(arg, parmtype);
        int arenaparm = !arenameth && parmtype && parmtype->tag == RefTag && ((RefNode *)parmtype)->lifename != NULL
            && isref && argtype->tag == RefTag && (permGetFlags(((RefNode *)argtype)->perm) & MayWrite)
            && pwIsNoLoanMut(storedin) && !lifeSlotted(storedin);
        if ((arenaplace || arenaparm) && depth == 0)
            depth = 1;
        if (depth == 0)
            continue;
        INode *pointee = parmtype ? lifePointee(parmtype) : NULL;
        if (arenaparm)
            pointee = parmtype;
        // What a writable borrow points at, where it holds no borrow but
        // ''static' ones and no writable borrow leads further, takes only a
        // global's loans: the callee may store nothing else there
        // (loanStoredApart)
        int globalonly = isref && depth == 1 && !arenaplace && !arenaparm && !itypeCarriesEndingBorrow(storedin);
        PathSet *others = NULL;
        // What is borrowed through a shared owner and may be stored here (pwStoreReach),
        // asked by what the place holds, by the parameter's type
        PathSet *reached = NULL;
        FnSigNode *callsig = NULL;
        INode *wanted = NULL;
        if (how == LoanEscapeCall && !arenaplace) {
            callsig = (FnSigNode *)iexpGetDerefTypeDcl(((FnCallNode *)node)->objfn);
            if (callsig->tag != FnSigTag)
                callsig = NULL;
            else {
                wanted = at < callsig->parms->used ? iexpGetTypeDcl(nodesGet(callsig->parms, at)) : argtype;
                if (pwIsBorrowed(wanted))
                    wanted = ((RefNode *)wanted)->vtexp;
            }
        }
        // A writable borrow of an arena among the arguments is a place the
        // callee may store anything into (it holds borrows through raw memory,
        // and its own parameter is not a target the walk asks, Bug 51), so no
        // argument's loan can be shown stored nowhere by its type
        int arenaarg = 0;
        for (uint32_t j = 0; j < nargs; ++j) {
            INode *jt = iexpGetTypeDcl(parts[j]);
            if (pwIsBorrowed(jt) && jt->tag == RefTag && (permGetFlags(((RefNode *)jt)->perm) & MayWrite)
                    && pwIsNoLoanMut(((RefNode *)jt)->vtexp))
                arenaarg = 1;
        }
        // A call's argument stored in what it borrows
        PathSet *self = NULL;
        if (how == LoanEscapeCall && !arenaplace && !arenaparm)
            self = pwSelfStored(callsig, sig, at, argtype, argsets[at], globalonly);
        // A writable borrow of a place that holds both a trait object and a place the callee may
        // fill from it (row 1039): what the callee stores into the place from the object is
        // a downcast's value, as when another argument gave it, whatever the place's type shows
        INode *selfnarrow = NULL;
        if (callsig && wanted && isref && argtype->tag == RefTag && (permGetFlags(((RefNode *)argtype)->perm) & MayWrite)
                && !arenaplace && !arenaparm && argsets[at])
            pwStoreReach((FnCallNode *)node, at, at, callsig, wanted, argsets[at], NULL, &selfnarrow);
        for (uint32_t i = 0; i < nargs; ++i) {
            if (i == at || argsets[i] == NULL || (arenaplace && pwParmBorrowed(arenameth, i)))
                continue;
            // A value made only of the receiver's own path stays in its arena
            if (arenaplace && pwStoredOnlyBy(parts[i], parts[0]))
                continue;
            // The arena reads what it holds only when it finalizes it. A
            // value whose death reads no borrow is no store: its borrows stay
            // on the handle the call returns, which carries them
            if (arenaplace && !itypeDropReadsBorrow(iexpGetTypeDcl(parts[i])))
                continue;
            // A parameter with no lifetime named shares none with the arena
            if (arenaparm && i < sig->parms->used && lifeHolds(((IExpNode *)nodesGet(sig->parms, i))->vtype, NULL))
                continue;
            PathSet *carried = argsets[i];
            // The trait, where what this argument gives the place is held as a downcast's value is
            INode *narrows = NULL;
            if (callsig)
                reached = pwStoreReach((FnCallNode *)node, at, i, callsig, wanted,
                    pwArgCarriesTo(sig, i, pointee, carried, globalonly), reached, &narrows);
            // A borrow written as the argument is stored itself only where
            // the place's type can hold a borrow of something reachable inside
            // what it borrows (itypeMayHoldBorrowInside: the type, its fields
            // and elements, what it owns). The world's pool and the list of its
            // creatures, each lent '&mut' to one call, are not stored in each
            // other; 'put(&mut h, &mut l)' with 'h' holding a '&Pt' and 'l' a
            // 'List[Pt]' is (Bug 77)
            INode *site = pwLendSite(parts[i]);
            uint32_t own = site ? loanAt(site) : 0;
            if (own && how == LoanEscapeCall && !arenaarg && !arenaplace && !arenaparm && pathSetHas(carried, own) && !itypeMayHoldBorrowInside(storedin,
                    itypeGetTypeDcl(((RefNode *)iexpGetTypeDcl(site))->vtexp),
                    !(permGetFlags(((RefNode *)iexpGetTypeDcl(site))->perm) & MayWrite)))
                carried = pathSetWithout(carried, own);
            // One written name ties this argument to the writable one, as the
            // elided signature's one name does: what the place shows only
            // unnamed (loanStoredApart) takes it whole
            PathSet *given;
            if (parmtype && pointee && i < sig->parms->used && !arenaplace && !arenaparm
                    && loanSameOwnName(parmtype, ((IExpNode *)nodesGet(sig->parms, i))->vtype) && lifeHolds(pointee, NULL))
                given = carried;
            else if (arenaplace)
                // An arena keeps what it is handed through raw memory, so its
                // signature's lifetimes (a type parameter's own, '+T) say nothing
                // of where the value goes (row 1409)
                given = carried;
            else
                given = pwArgCarriesTo(sig, i, pointee, carried, globalonly);
            if (narrows)
                given = pwNarrowSet(given, given, narrows);
            others = pathSetUnion(others, given);
        }
        if (others == NULL && reached == NULL && self == NULL && selfnarrow == NULL)
            continue;
        // The callee may store what it reads through an argument, so which
        // of the loans its borrows point at is not known: every one is both
        // near and far
        others = pathSetUntagged(pathSetUnsure(others));
        reached = pathSetUntagged(pathSetUnsure(reached));
        stored = pathSetUnion(stored, others);
        // The argument's own borrow lands as the others do, but is not what the
        // call hands out, is no borrow of a part for loanSelfStore, and may
        // be in what it borrows for as long as that lives: it escapes only past
        // there, so it is not among the 'foreign' loans those are asked of
        PathSet *foreign = others;
        self = pathSetUntagged(pathSetUnsure(self));
        others = pathSetUnion(others, self);
        uint32_t local = loanLocalIn(foreign);
        uint32_t selflocal = loanLocalIn(self);
        Place target;
        int found = 1;
        if (at == 0 && recvpl)
            target = *recvpl;
        else
            found = pwStoreTarget(arg, &target);
        if (!found) {
            // Nowhere the walk follows: the argument's own loans are all
            // there is to go by, where its borrows point and further on
            int beyond = depth > 1;
            if (arenaplace) {
                // An arena reached by a route the walk does not follow (a
                // reference made from a raw pointer, which is how DynArena
                // reaches its inner arena: that store is trusted, see its
                // 'alloc'): only the loans the reference carries are known.
                // A reference carrying any other loan has an origin the walk
                // cannot place (a method's result): it may be anywhere, so
                // no local's borrow may be stored in it
                VarDclNode *through;
                int known = argsets[at] && argsets[at]->cnt;
                if (known && local && loanArenaChecked(others, argsets[at], NULL))
                    loanEscape(node, local, how);
                uint32_t apart = known ? loanArenaApart(others, argsets[at], NULL, &through) : 0;
                if (apart)
                    loanApart(node, apart, through, how);
                continue;
            }
            if (selflocal && loanMayPointOut(argsets[at], isref ? storedin : NULL, 0))
                loanEscape(node, selflocal, how);
            if (local && loanMayPointOut(argsets[at], isref && !beyond ? storedin : NULL, beyond))
                loanEscape(node, local, how);
            else
                pwStoreApart(node, argsets[at], beyond, 0, others, how, 0, 0);
            pwStoreLands(argsets[at], beyond, others, 0);
            if (reached)
                pwStoreMarkAdd((PwStoreMark){ reached, argsets[at], beyond, 0, 0, 0, 0 });
            continue;
        }
        // The nearest place it may land in is the target, where a reference
        // points, or a borrow past the place a value is read from; the
        // furthest, 'depth' borrows past the argument
        int from = pwPlaceLevel(&target) + !isref;
        int to = from + depth - 1;
        Place reach = target;
        if (to > pwPlaceLevel(&target)) {
            reach.deref = 1;
            reach.far = to > 1;
            reach.referent = NULL;
        }
        // Where it may outlive the function, what is stored there may carry
        // no borrow of the function's own storage
        if (pwPlaceOutlives(&reach)) {
            pwHiddenLeaves(node, foreign, storedin, how);
            for (uint32_t i = 0; i < nargs; ++i) {
                if (i != at)
                    pwHiddenStored(node, argsets[i], iexpGetTypeDcl(parts[i]), storedin, how);
            }
        }
        // Past what the argument borrows, only into what is held there now
        if (selflocal && (pwPlaceOutlives(&target)
                || (reach.deref && pathVars[target.var].holds && pwPlaceOutlives(&reach))))
            loanEscape(node, selflocal, how);
        if (local && pwPlaceOutlives(&reach))
            loanEscape(node, local, how);
        else if (reach.deref) {
            // What belongs to the arena itself is no self-store (Bug 48's exception)
            uint32_t own = !arenaplace && !arenaparm && pwPlaceOutlives(&reach) ? loanNamedThroughIn(foreign, target.var) : 0;
            if (own)
                loanSelfStore(node, own, &target, how);
            if (arenaplace) {
                // An arena reached through a reference takes of the caller's
                // loans only its own: those of the parameter it was reached by
                VarDclNode *through;
                uint32_t apart = loanArenaApart(others, pathVars[target.var].holds, pathVars[target.var].var, &through);
                if (apart)
                    loanApart(node, apart, through, how);
            }
            else
                // Only a store one borrow deep has a node to ask about
                pwStoreApart(node, pathVars[target.var].holds, reach.far, 0, others, how,
                    pwByParm(pathVars[target.var].var), isref && depth == 1 && !itypeDropReadsBorrow(storedin));
        }
        // What the place holds now, taken as a downcast's value, may be stored back into it
        if (selfnarrow && pathVars[target.var].holds)
            others = pathSetUnion(others, pwNarrowSet(pathVars[target.var].holds, pathVars[target.var].holds, selfnarrow));
        pwHandedOwned(&reach, others);
        pwStoreInto(target.var, from, to > 2 ? 2 : to, others);
        pwStoreSharers(&reach, from, to > 2 ? 2 : to, others);
        if (reached)
            pwStoreMarkAdd((PwStoreMark){ reached, NULL, 0, 1, target.var, from, to > 2 ? 2 : to });
    }
    return stored;
}

// Borrows made one value, or one value given another part: a literal's
// elements (a struct, a tuple, an array, a closure's captures), or a value
// stored in a field of a local aggregate beside what that aggregate holds.
// Each part is asked what a call's argument is (pwPartsStore); a part that is
// a way to store (itypeWritableBorrowDepth) and another's loans that a store
// through it may land wherever it reaches are the broken rule, reported where
// the value is formed. A literal of a struct declaring lifetimes names which
// field holds which, so the slot tags answer there and it is not asked.
static void pwJoinStores(INode *node, INode **parts, PathSet **sets, uint32_t n) {
    if (!pathLoans || n < 2)
        return;
    for (uint32_t i = 0; i < n; ++i) {
        if (sets[i] && sets[i]->cnt) {
            pwPartsStore(node, parts, sets, n, NULL, NULL, 0, NULL, LoanEscapeJoin);
            return;
        }
    }
}

// A call handed a writable borrow of a struct declaring lifetimes may move a
// borrow from one of its slots to another where its signature lets it: where
// the slots are not named apart there (lifeSlotsApart), the loans the struct's
// holder holds are no longer known by slot
static void pwCallMoves(FnCallNode *call, FnSigNode *sig, Place *recvpl) {
    if (call->args == NULL)
        return;
    uint32_t nargs = call->args->used;
    for (uint32_t at = 0; at < nargs; ++at) {
        INode *arg = nodesGet(call->args, at);
        INode *argtype = iexpGetTypeDcl(arg);
        if (!pwIsBorrowed(argtype) || !(permGetFlags(((RefNode *)argtype)->perm) & MayWrite)
            || (lifeSlotted(((RefNode *)argtype)->vtexp) == NULL && !lifeTpSlotted(((RefNode *)argtype)->vtexp)))
            continue;
        INode *pointee = sig && at < sig->parms->used
            ? lifePointee(((IExpNode *)nodesGet(sig->parms, at))->vtype) : ((RefNode *)argtype)->vtexp;
        if (lifeSlotted(((RefNode *)argtype)->vtexp) ? lifeSlotsApart(sig, pointee) : lifeTpSlotsApart(sig, pointee))
            continue;
        Place target;
        if (at == 0 && recvpl)
            target = *recvpl;
        else if (!pwStoreTarget(arg, &target))
            continue;
        pwUntagHolder(target.var);
    }
}

// An argument for a parameter whose reference is written ''static' may carry
// no loan but of a global: fnCallStaticArgs checks a borrow's lifetime, and
// this what a variable holds now. So may what an argument lends through a
// part a type parameter's ''static' bound makes global (lifePartStatic): a
// reference's own part is its near loans, what it holds its far ones, and
// what a value passed by value holds all of them.
static void pwStaticArgs(FnCallNode *call, FnSigNode *sig, PathSet **argsets) {
    if (call->args == NULL)
        return;
    uint32_t nargs = call->args->used < sig->parms->used ? call->args->used : sig->parms->used;
    for (uint32_t i = 0; i < nargs; ++i) {
        INode *parmtype = ((IExpNode *)nodesGet(sig->parms, i))->vtype;
        if (lifeIsStatic(parmtype)) {
            uint32_t loan = loanNotGlobalIn(argsets[i]);
            if (loan)
                loanNotGlobal(nodesGet(call->args, i), loan, NULL);
            continue;
        }
        if (!sig->lifestatic)
            continue;
        // A virtual reference bounded by ''static', '&<Trait + 'static': what
        // the value handed for it points at holds only global borrows. A bound
        // of another lifetime is the callee's name, which this function's
        // order knows nothing of: what it lets flow, the call carries.
        if (lifeVirtBound(parmtype) == staticLifeName) {
            uint32_t loan = loanNotBoundIn(pwSig, argsets[i], staticLifeName);
            if (loan)
                loanNotBound(nodesGet(call->args, i), loan, staticLifeName);
            continue;
        }
        int isref = lifeIsOwnBorrow(parmtype);
        int own = isref && lifePartStatic(sig, parmtype, LifePartOwn);
        int held = 0;
        INode *heldtype = lifeHeld(parmtype);
        if (heldtype) {
            StructNode *slotted = lifeSlotted(heldtype);
            uint32_t nparts = slotted ? slotted->lifeparms->count : 1;
            for (uint32_t k = 0; k < nparts; ++k)
                held |= lifePartStatic(sig, parmtype, slotted ? LifePartSlot + k : LifePartHeld);
        }
        if (!own && !held)
            continue;
        uint32_t loan = loanNotGlobalInAs(argsets[i], isref ? own : held, held);
        if (loan)
            loanNotGlobal(nodesGet(call->args, i), loan, lifeStaticBoundOf(sig, parmtype));
    }
}

int flowWalkFinal = 0;
char *flowOwnDir = NULL;
int flowShapeRetry = 0;

// A borrow into a collection that changes shape (shapeinfer.h) through a path
// others share: the walk marks its loan, and asks of every call made while it is
// held whether the call could reshape the collection (reshape.h). Part (a) of the
// rule, the same name changing it, is the loan's own freezing (loanFreezeShared).
//
// Marked unless the reference the place is reached through is read-only and what
// it was borrowed from is a place this function holds a loan on that nothing else
// may change while the reference is used: then there is no other name
static int pwHeldExcluding(Place *pl, int sharedok) {
    PathSet *held = pathVars[pl->var].holds;
    if (held == NULL || held->cnt == 0)
        return 0;
    for (uint32_t i = 0; i < held->cnt; ++i) {
        // A loan of a place others reach by another way (Place.uniway) excludes no writer
        if (sharedok ? !loanExcludesWriters(held->ids[i]) : !loanIsExclusive(held->ids[i]))
            return 0;
        if (loanPlaceOf(held->ids[i])->uniway)
            return 0;
    }
    return 1;
}

static int pwShapeBorrow(Place *recvpl, uint32_t recvloan, INode *container) {
    VarDclNode *rv = pathVars[recvpl->var].var;
    INode *rt = rv ? itypeGetTypeDcl(rv->vtype) : NULL;
    int frozen = recvpl->deref && !recvpl->owned && rt && rt->tag == RefTag
        && (pwHeldExcluding(recvpl, 0) || (!(permGetFlags(((RefNode *)rt)->perm) & MayWrite) && pwHeldExcluding(recvpl, 1)));
    if (!frozen)
        loanShapeMark(recvloan, container);
    // Frozen because the reference holds a 'mut' borrow of a 'uni' source and nothing else
    // reaches the source yet: marked when something does
    else if (loanHoldsUniqMut(pathVars[recvpl->var].holds))
        loanShapeLazy(recvloan, container);
    return !frozen;
}

// Does this struct hold values of the type 'cont' only in the block its own pointer, reference
// or array field points at (a 'List[String]': 'ptr *String'), so that an element of it that
// 'cont' names is in its own storage? Every field either reaches no 'cont' or is that pointer
static int pwHoldsElements(INode *holder, INode *cont) {
    int found = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&((StructNode *)holder)->fields, cnt, nodesp)) {
        INode *ft = itypeGetTypeDcl(((IExpNode *)*nodesp)->vtype);
        if (ft == NULL)
            return 0;
        if (reshapeReach(ft, cont, 0) == 0)
            continue;
        INode *pointee = ft->tag == PtrTag ? ((StarNode *)ft)->vtexp
            : (ft->tag == RefTag || ft->tag == ArrayRefTag) ? ((RefNode *)ft)->vtexp : NULL;
        pointee = pointee ? itypeGetTypeDcl(pointee) : NULL;
        if (pointee && pointee->tag == ArrayTag)
            pointee = itypeGetTypeDcl(arrayElemType(pointee));
        if (pointee != cont)
            return 0;
        found = 1;
    }
    return found && ((StructNode *)holder)->derived == NULL;
}

// The struct a field access names a field of ('item.label': Item); NULL for a trait or an enum, whose
// fields other types hold too
static INode *pwFieldParent(INode *fld) {
    INode *parent = iexpGetTypeDcl(((FnCallNode *)fld)->objfn);
    if (parent && (parent->tag == RefTag || parent->tag == ArrayRefTag))
        parent = itypeGetTypeDcl(((RefNode *)parent)->vtexp);
    if (parent == NULL || parent->tag != StructTag || (parent->flags & TraitType))
        return NULL;
    return parent;
}

// Is the value a field access names in the struct itself, rather than behind a reference or pointer the
// field holds (which may point anywhere)?
static int pwFieldHeldByValue(INode *fld) {
    INode *t = iexpGetTypeDcl(fld);
    return t != NULL && t->tag != RefTag && t->tag != ArrayRefTag && t->tag != VirtRefTag && t->tag != PtrTag;
}

// The struct whose field a call's receiver is ('ui.input.clipboard.append(..)': Input), when the receiver
// is written as a field access, through borrows and conversions; NULL for any other receiver (a name, an
// element a call returned), for a field that holds a reference or pointer (the value is not in the struct),
// and for a variant of an enum, whose sibling variants share its storage. A value is the field of one
// struct only, so a receiver that is a field of a struct other than the viewed value's owner is another
// value than the one the view is into (reshapeCall, 'recvowner')
// 'owning' counts a field holding an owning reference ('Uni', 'Rc') as held by the struct too: what it
// points at is the struct's to free (a store over it)
INode *pwReceiverFieldOwner(INode *recv, int owning) {
    for (;;) {
        recv = reshapeUnborrow(recv);
        if (recv->tag == CastTag && !(recv->flags & FlagConvert))
            recv = ((CastNode *)recv)->exp;
        else if (recv->tag == BorrowTag || recv->tag == ArrayBorrowTag)
            recv = ((RefNode *)recv)->vtexp;
        else
            break;
    }
    if (recv->tag != FldAccessTag)
        return NULL;
    if (!pwFieldHeldByValue(recv)) {
        INode *ft = iexpGetTypeDcl(recv);
        if (!owning || ft == NULL || (ft->tag != RefTag && ft->tag != VirtRefTag && ft->tag != ArrayRefTag)
                || !((RefNode *)ft)->region || !regionIsOwning(((RefNode *)ft)->region))
            return NULL;
    }
    INode *parent = pwFieldParent(recv);
    INode *base = parent ? ((StructNode *)parent)->basetrait : NULL;
    if (base && reshapeIsSum(itypeGetTypeDcl(base)))
        return NULL;
    return parent;
}

// The struct a borrow of the container 'cont' is into, when the borrow was taken through a field
// or an element of one: a call can reshape the container only by reaching that struct, or by a
// reference that points at a container of that type (reshapeCall). 'recv' is the receiver
// that is lent. It is
// - a field of a struct ('item.label' of 'item.label.view()', 'self.items'): that struct, where
//   the field holds the container by value (a field that is a reference or pointer to it is only a
//   borrow of a container some other struct holds: no owner);
// - the element a method of a struct returned ('ui.texts[id]'), where that struct holds its
//   elements in its own block (pwHoldsElements: a 'List[String]') and the call is handed no other
//   borrow the element could come from: that struct.
// NULL otherwise ('s.view()', a value a call returned from somewhere else), and where the struct
// is a trait or an enum, whose fields other types hold too, so that the borrow's value may be
// the field of a type that implements it (reshapeIsSum)
static INode *pwViewOwner(INode *recv, INode *cont, int *byvalue) {
    *byvalue = 1;
    for (;;) {
        if (recv->tag == CastTag && !(recv->flags & FlagConvert))
            recv = ((CastNode *)recv)->exp;
        else if (recv->tag == BorrowTag || recv->tag == ArrayBorrowTag)
            recv = ((RefNode *)recv)->vtexp;
        else if (recv->tag == DerefTag)
            recv = ((StarNode *)recv)->vtexp;
        else
            break;
    }
    if (recv->tag == FldAccessTag) {
        // A field that is itself a reference or pointer ('r.s' of 'r.s.view()', 'r.s &mut String')
        // only borrows the value it points at, which another struct holds: the struct holding the
        // reference is not the owner of what is viewed
        *byvalue = pwFieldHeldByValue(recv);
        return *byvalue ? pwFieldParent(recv) : NULL;
    }
    if (recv->tag != FnCallTag)
        return NULL;
    FnCallNode *call = (FnCallNode *)recv;
    if (call->args == NULL || call->args->used == 0 || (call->flags & (FlagVDisp | FlagLvalOp)))
        return NULL;
    INode *rt = iexpGetTypeDcl(recv);
    if (rt->tag != RefTag || itypeGetTypeDcl(((RefNode *)rt)->vtexp) != cont)
        return NULL;
    INode *selft = iexpGetTypeDcl(nodesGet(call->args, 0));
    INode *holder = selft->tag == RefTag ? itypeGetTypeDcl(((RefNode *)selft)->vtexp) : NULL;
    if (holder == NULL || holder->tag != StructTag || (holder->flags & TraitType) || !pwHoldsElements(holder, cont))
        return NULL;
    for (uint32_t k = 1; k < call->args->used; ++k) {
        // A literal, or the caller's file a default argument gives, is no storage of the list's
        INode *arg = nodesGet(call->args, k);
        if (arg->tag != StringLitTag && !intrinsicIsSrcDefault(arg) && pwCarries(iexpGetTypeDcl(arg)))
            return NULL;
    }
    return holder;
}

// Did this method return an element out of its receiver's own block: a borrow of a struct held in
// the block of 'container' (a 'List[Item]''s '[]' returns an '&Item'), with the receiver reached
// through a reference nothing writes by, so that the element is in that 'imm' path too? Then a
// borrow the call carries is of that element and of nothing else the receiver reaches: not of what
// a '&mut' field of the receiver points at, and (pwHoldsElements) the call is handed no other
// borrow the element could come from. No 'var' global may reach the element's type, for a method
// whose body is another's could return a borrow of one, and that is not an 'imm' path.
static int pwElemView(FnCallNode *call, INode *container, Place *recvpl) {
    if (!recvpl->shared || recvpl->shwrite || call->args == NULL || call->args->used == 0
            || (call->flags & (FlagVDisp | FlagLvalOp)))
        return 0;
    INode *rt = iexpGetTypeDcl((INode *)call);
    if (rt->tag != RefTag)
        return 0;
    INode *elem = itypeGetTypeDcl(((RefNode *)rt)->vtexp);
    if (elem == NULL || elem->tag != StructTag || (elem->flags & TraitType) || !pwHoldsElements(container, elem))
        return 0;
    for (uint32_t k = 1; k < call->args->used; ++k) {
        INode *arg = nodesGet(call->args, k);
        if (arg->tag != StringLitTag && !intrinsicIsSrcDefault(arg) && pwCarries(iexpGetTypeDcl(arg)))
            return 0;
    }
    return !reshapeMutGlobalsReach(elem);
}

// The borrow a call returned out of a container that changes shape, carrying the loan
// 'loan' of the place 'pl' (a method's receiver, or a reference a free function was
// handed): the place is frozen against a change through the same name
// (loanFreezeShared), and the loan marked for the shape check, which asks of every
// later call whether it could reshape the container through another name. Marked where
// others may write by the path (a shared one), and where the source is reached as 'uni'
// but is lent by a 'mut' borrow (an alias loan), or a 'mut' borrow of it is held beside
// this one. Where it is not marked, a borrow that writes freezes the place entirely.
static void pwShapeLent(Place *pl, uint32_t loan, INode *container, int ofarg) {
    int marked = 0;
    if (pl->shwrite)
        marked = pwShapeBorrow(pl, loan, container);
    else if (!pl->shared) {
        // A source no other name reaches yet is frozen as it always was: marked once one does
        // (loanAliasMet). A reference a free function was handed is a borrow of the collection
        // itself more often than into it (a generator over a '&mut List'), which the callee
        // using its own borrow must be let reshape: only a method's receiver is followed so
        if (loanAliasedAt(pl) || loanIsAliased(loan)) {
            loanShapeMark(loan, container);
            marked = 1;
        }
        else if (loanUniqAlias(loan) && !ofarg) {
            loanShapeLazy(loan, container);
            marked = 1;
        }
    }
    // Followed by the shape check, a borrow through a shared path is an alias loan whether it
    // writes or not: the path stays readable, lendable and writable, a change of its shape
    // being what is refused. Not followed, it freezes the path as a local's loan does
    if (!marked) {
        loanFreezeShared(loan);
        loanFreezeWritable(loan);
    }
    // A place in a 'var' global is asked of every call, which may write the global by its name
    // (reshapeCall's 'globalview'). A loan only marked lazily (an exclusive one) is asked too: its
    // freezing stops the global's own name in this function, never a callee that writes it by name
    if (loanPlaceInGlobal(pl))
        loanShapeMark(loan, container);
    else if (loanShapeContainer(loan) == NULL)
        loanShapeRefView(loan, container);
    // Through a 'uni' reference that others may reach (Place.uniway): marked, whatever froze it,
    // since the freezing is of this name only
    if (pl->uniway)
        loanShapeMark(loan, container);
}

// A borrow into what an owning reference points at ('&mut *s', a field of what 'so' owns, the
// owner lent where a borrow of its contents is wanted), the place reached through the owner
// 'pl.ownertype' dereferenced. Storing over the owner frees what the borrow points at, as a
// list replaced frees its block, and another name for the owner's place can do it (a second
// '&mut' parameter, an alias loan of a local lent beside it). So the loan is marked for the
// shape check as a borrow into a collection through a shared path is, with the owner as its
// container (reshape.h, reshapeOwnerCont): every later call that is handed a way to write an
// owner of the type and stores over one, and every store over one, is asked while the borrow
// is used. Unlike a collection's borrow it freezes nothing more than the loan already does.
static void pwOwnerLent(Place *pl, uint32_t loan) {
    INode *cont = reshapeOwnerCont(pl->ownertype);
    if (pl->shwrite)
        pwShapeBorrow(pl, loan, cont);
    else if (!pl->shared) {
        if (loanAliasedAt(pl) || loanIsAliased(loan))
            loanShapeMark(loan, cont);
        else if (loanUniqAlias(loan))
            loanShapeLazy(loan, cont);
    }
    if (loanShapeContainer(loan) == NULL)
        loanShapeRefView(loan, cont);
    if (pl->uniway)
        loanShapeMark(loan, cont);
}

// What a result from behind a virtual reference may point at: nothing says what holds it,
// so each store and call is asked of what it could free that holds one (below, pwReach)
typedef struct PwUnseen PwUnseen;
static int pwUnseenStoreHits(INode *lval, PwUnseen *unseen);
static uint32_t pwUnseenConts(FnCallNode *call, PwUnseen *unseen, INode ***conts);
static uint32_t pwUnseenTypeConts(INode *type, PwUnseen *unseen, INode ***conts);

// A call of another module's function handed a borrow of a 'var' global that is not that
// module's (flowGateGlobalHanded): the function's body was checked without this global, so
// it could not tell that what it was lent may be one, and it may store over it by name while
// it holds a view of it. The call is asked as any call is of a borrow into a global: may it
// write a value of this type through a global
static void pwGlobalHanded(FnCallNode *call, PathSet **argsets) {
    INode *cont;
    if (!flowGateGlobalHanded(call, argsets, &cont))
        return;
    uint32_t unsettled = shapeUnsettled;
    int writes = reshapeCallWritesGlobalByName(call, cont);
    // A body this leans on is not checked yet: the verdict waits for the walk made again at the
    // end of type check
    if (shapeUnsettled != unsettled && !flowWalkFinal) {
        flowShapeRetry = 1;
        return;
    }
    if (!writes)
        return;
    errorMsgNode((INode *)call, reshapeIsSum(cont) ? ErrorVariantReshape : ErrorShapeReshape,
        "This call is handed a borrow of a 'var' global that another module's function may hold a view of, but that function's body was checked without this module's globals, so it does not know the global may change under it, and it (or what it calls) may store over the global by name, changing its shape (freeing what the view points at). Hand it a copy, or a local, instead.");
}

// A call's borrow of a field place whose chain of owners cannot lead to the viewed value (ArgPlaceApart).
// A set of types, 'n' of them in 'set' (PwApartCap at most): is 't' one?
#define PwApartCap 256
static int pwTypeIn(INode *t, INode **set, int n) {
    for (int i = 0; i < n; ++i) {
        if (set[i] == t || itypeIsSame(set[i], t))
            return 1;
    }
    return 0;
}

// Add to 'set' the struct, array and tuple types a value of 'type' is made of: its fields, elements and
// variants, and the pointee of any reference or pointer it holds (a superset of what it owns).
// Primitives are left out, or every struct would hold one. Returns 1 where it cannot be told: too
// many types, an open trait or a virtual reference (anything may be behind it)
static int pwClosureAdd(INode *type, INode **set, int *n) {
    type = type ? itypeGetTypeDcl(type) : NULL;
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
        return pwClosureAdd(((RefNode *)type)->vtexp, set, n);
    case PtrTag:
    {
        // (the allocator region every collection points at is not what a view is into)
        INode *pointee = itypeGetTypeDcl(((StarNode *)type)->vtexp);
        if (pointee && coreIsRegion(pointee))
            return 0;
        return pwClosureAdd(pointee, set, n);
    }
    case VirtRefTag:
        return 1;
    case ArrayTag:
        if (pwTypeIn(type, set, *n))
            return 0;
        if (*n >= PwApartCap)
            return 1;
        set[(*n)++] = type;
        return pwClosureAdd(arrayElemType(type), set, n);
    case TTupleTag:
    {
        if (pwTypeIn(type, set, *n))
            return 0;
        if (*n >= PwApartCap)
            return 1;
        set[(*n)++] = type;
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (pwClosureAdd(*nodesp, set, n))
                return 1;
        }
        return 0;
    }
    case StructTag:
    {
        StructNode *st = (StructNode *)type;
        // An enum is a closed set of variants ('derived'), each added below as a struct's fields are;
        // only a trait with no such set may hold anything (byvalue.c, byValueOpenTrait, tests the same)
        if ((st->flags & TraitType) && !(st->flags & EnumType))
            return 1;
        if (pwTypeIn(type, set, *n))
            return 0;
        if (*n >= PwApartCap)
            return 1;
        set[(*n)++] = type;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&st->fields, cnt, nodesp)) {
            if (pwClosureAdd(((IExpNode *)*nodesp)->vtype, set, n))
                return 1;
        }
        if (st->derived) {
            for (nodesFor(st->derived, cnt, nodesp)) {
                if (pwClosureAdd(*nodesp, set, n))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

// Is the argument borrow 'ba' ('&mut self.pool'), of a place that is a field chain held by value
// from a variable other than the loan's own root, a value apart from what the loan's view points into?
// The view is into a value of type E (loanShapeRootType); two objects overlap only if one owns the
// other. With V the by-value closure of E (and the loan's collection and owner), and the place's chain of
// types A (the root variable's type, each field's, down to the place's own type T), all must hold:
// no A before T is in V (the place's root is not in the view's chain, nor is E on the place's path);
// where the place is a whole variable, T is not in V; E is not in the closure of T (the place does not
// contain the view's entry), and nothing T holds is in V. T itself may be the collection's type: it
// sits under a parent that is not in V ('pushAll(&mut pool, tokens[0].view())')
static int pwPlaceApart(uint32_t loan, INode *ba, INode *cont, INode *owner) {
    VarDclNode *lvar = NULL;
    INode *entry = loanShapeRootType(loan, &lvar);
    entry = entry ? itypeGetTypeDcl(entry) : NULL;
    if (entry == NULL || lvar == NULL)
        return 0;
    // The chain of types, the place's own type first, the root variable's last
    INode *chain[8];
    int nc = 0;
    INode *e = ((RefNode *)ba)->vtexp;
    for (;;) {
        while (e->tag == CastTag && !(e->flags & FlagConvert))
            e = ((CastNode *)e)->exp;
        if (e->tag == FldAccessTag) {
            if (nc >= 7 || !pwFieldHeldByValue(e))
                return 0;
            chain[nc++] = iexpGetTypeDcl(e);
            e = ((FnCallNode *)e)->objfn;
        }
        else if (e->tag == DerefTag && nc > 0)
            e = ((StarNode *)e)->vtexp;
        else
            break;
    }
    VarDclNode *rv = pwNamedVar(e);
    if (rv == NULL || rv == lvar)
        return 0;
    INode *rt = itypeGetTypeDcl(rv->vtype);
    if (rt == NULL)
        return 0;
    if (nc > 0) {
        // A field reached through a reference ('self.pool'): the root is what it points at
        if (rt->tag == RefTag)
            rt = itypeGetTypeDcl(((RefNode *)rt)->vtexp);
        else if (rt->tag == ArrayRefTag || rt->tag == VirtRefTag || rt->tag == PtrTag)
            return 0;
        if (rt == NULL)
            return 0;
    }
    chain[nc++] = rt;
    INode *vset[PwApartCap];
    int nv = 0;
    if (pwClosureAdd(entry, vset, &nv))
        return 0;
    if (cont && !pwTypeIn(cont, vset, nv) && nv < PwApartCap)
        vset[nv++] = cont;
    if (owner && !pwTypeIn(owner, vset, nv) && nv < PwApartCap)
        vset[nv++] = owner;
    for (int i = 1; i < nc; ++i) {
        if (pwTypeIn(chain[i], vset, nv))
            return 0;
    }
    if (nc == 1 && pwTypeIn(chain[0], vset, nv))
        return 0;
    INode *tset[PwApartCap];
    int nt = 0;
    if (pwClosureAdd(chain[0], tset, &nt) || pwTypeIn(entry, tset, nt))
        return 0;
    for (int i = (nt > 0 && tset[0] == itypeGetTypeDcl(chain[0])) ? 1 : 0; i < nt; ++i) {
        if (pwTypeIn(tset[i], vset, nv))
            return 0;
    }
    return 1;
}

// As pwClosureAdd, but only what a value owns by value: its fields, elements and variants, and the block of
// elements a shape-changing struct held by value points at ('List[Member]': its pointer). Any other reference or
// pointer, an 'Rc', a virtual reference or an open trait may lead anywhere: returns 1.
// With 'readrefs' (row 1168, pwOwnHolder's shortcut) a reference that cannot write (no 'mut', 'mut1' or 'uni'
// permission, not a lock) is followed to its pointee instead: a value holding only those changes nothing but what
// it owns, and the pointee is walked for any write-capable path it holds in its turn
static int pwClosureBy(INode *type, INode **set, int *n, int readrefs) {
    type = type ? itypeGetTypeDcl(type) : NULL;
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
    {
        RefNode *ref = (RefNode *)type;
        if (!readrefs || permIsLock(ref->perm) || (permGetFlags(ref->perm) & MayWrite))
            return 1;
        return pwClosureBy(ref->vtexp, set, n, readrefs);
    }
    case VirtRefTag:
    case PtrTag:
        return 1;
    case ArrayTag:
        if (pwTypeIn(type, set, *n))
            return 0;
        if (*n >= PwApartCap)
            return 1;
        set[(*n)++] = type;
        return pwClosureBy(arrayElemType(type), set, n, readrefs);
    case TTupleTag:
    {
        if (pwTypeIn(type, set, *n))
            return 0;
        if (*n >= PwApartCap)
            return 1;
        set[(*n)++] = type;
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (pwClosureBy(*nodesp, set, n, readrefs))
                return 1;
        }
        return 0;
    }
    case StructTag:
    {
        StructNode *st = (StructNode *)type;
        if ((st->flags & TraitType) && !(st->flags & EnumType))
            return 1;
        if (pwTypeIn(type, set, *n))
            return 0;
        if (*n >= PwApartCap)
            return 1;
        set[(*n)++] = type;
        int ownblock = !(st->flags & EnumType) && shapeChanging(st);
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&st->fields, cnt, nodesp)) {
            INode *ftype = ((IExpNode *)*nodesp)->vtype;
            INode *fdcl = itypeGetTypeDcl(ftype);
            if (fdcl && fdcl->tag == PtrTag) {
                // (the allocator region every collection points at is not owned by a value)
                INode *pointee = itypeGetTypeDcl(((StarNode *)fdcl)->vtexp);
                if (pointee && coreIsRegion(pointee))
                    continue;
                if (!ownblock || pwClosureBy(pointee, set, n, readrefs))
                    return 1;
            }
            else if (pwClosureBy(ftype, set, n, readrefs))
                return 1;
        }
        if (st->derived) {
            for (nodesFor(st->derived, cnt, nodesp)) {
                if (pwClosureBy(*nodesp, set, n, readrefs))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

static int pwValueClosure(INode *type, INode **set, int *n) {
    return pwClosureBy(type, set, n, 0);
}

int pwIsOwnedValue(INode *type) {
    INode *tset[PwApartCap];
    int nt = 0;
    return !pwValueClosure(type, tset, &nt);
}

// A loan whose only holder is this call's own argument 'arg' (no variable holds it, no operand around the call
// carries it), and which the argument reaches the loan's container from by value alone: a '&mut E' whose E holds
// the container as a field, element or variant, no reference, pointer, 'Rc' or virtual reference in between
// (pwValueClosure). The danger the shape check guards is a view held elsewhere across the call; here there is
// none. What the callee reshapes through the argument is below its referent, and ownership by value is a tree,
// so it is not the container the referent sits in. The callee's body is checked against its signature, so a
// borrow into what it reshapes cannot be returned or stored, and the loan's later life (the call's result) is
// followed as ever (pwShapeLent)
// 'recvop' is a method receiver that is a temporary reference made for this call ('stack[top].next()': the
// '&mut' the element index handed back), or NULL. Its own flight, and the stand-in that holds what the call's
// result yields (pwYieldStandIn), are this call's, not another holder's: nothing else holds the reference,
// so no view of the value it points at is held elsewhere across the call. A variable holding the loan, or any
// other operand in flight with it, still counts
// Row 1164: 'argvar' is the variable the argument names ('let e = &mut stack[top]; attach(e, ..)'), or NULL, and it
// is the one named holder that is not counted: it is the argument itself, handed to this call, and a variable
// whose last use is this argument is the argument for this rule, as the temporary receiver is. Whether it is
// the last use is not known here: the caller pends the conflict the call would have been refused with on the
// variable, so any later use of it fires it (pwShapeCall). '*viavar' is set when the variable held the loan
// (for a receiver that is a variable, 'recvop' is its name as well, so the receiver's closure test applies)
static int pwOwnHolder(uint32_t loan, INode *cont, INode *arg, PathSet *set, INode *recvop, VarDclNode *argvar,
        int *viavar) {
    VarDclNode *own = NULL;
    for (uint32_t i = 0; recvop && i < nyields; ++i) {
        if (yields[i].ref == recvop)
            own = yields[i].var;
    }
    INode *flight = recvop;
    if (own == NULL && argvar) {
        own = argvar;
        flight = recvop ? recvop : arg;
    }
    if (cont == NULL || set == NULL || !pathSetHasLoan(set, loan) || loanShapeHeldElsewhereBut(loan, flight, own))
        return 0;
    if (viavar && own && own == argvar && pathSetHasLoan(pathVars[pathVar(argvar)].holds, loan))
        *viavar = 1;
    INode *at = iexpGetTypeDcl(arg);
    if (at == NULL || at->tag != RefTag)
        return 0;
    INode *tset[PwApartCap];
    int nt = 0;
    // The receiver reference points at a value of the container's own type, and the only holder of a view of
    // the container is this call's own receiver reference. What the method reshapes is that value and what it
    // owns, which is below it; the container the view is of is not, unless the referent also holds a path that
    // can write back up to it. Types are compared, not values: a recursive type ('List[Node]' in a 'Node') has
    // an inner value of the container's type that is not the container, and a '&mut', an 'Rc' or a virtual
    // reference inside it may lead to the outer one, which the callee then frees from within (row 1168: a
    // finalizer of the element clearing the outer list through an 'Rc'). A '&' cannot write, so a referent
    // holding only those ('ListIter' holds a '&List') is still the case this was made for
    if (recvop && itypeGetTypeDcl(((RefNode *)at)->vtexp) == cont) {
        if (!pwClosureBy(((RefNode *)at)->vtexp, tset, &nt, 1))
            return 1;
        nt = 0;
    }
    if (pwValueClosure(((RefNode *)at)->vtexp, tset, &nt))
        return 0;
    return pwTypeIn(cont, tset, nt);
}

// A call's argument is a '&uni' reference nothing else reaches (ArgUniqueRef): a variable of a '&uni'
// type, handed as it is ('out', '&mut *out'), not read from where another holder may write (Place.uniway).
// A unique reference has no other path, so a view the caller holds is into it only if it was taken
// through that very variable (loanShapeThroughVar: 'out.view()', or a borrow of '*out' kept in another
// variable): then the argument is asked as before
static int pwUniqueRefArg(uint32_t loan, INode *arg) {
    INode *e = arg;
    for (;;) {
        if (e->tag == CastTag)
            e = ((CastNode *)e)->exp;
        else if ((e->tag == BorrowTag || e->tag == ArrayBorrowTag) && ((RefNode *)e)->vtexp->tag == DerefTag)
            e = ((StarNode *)((RefNode *)e)->vtexp)->vtexp;
        else
            break;
    }
    VarDclNode *var = pwNamedVar(e);
    if (var == NULL)
        return 0;
    INode *vt = itypeGetTypeDcl(var->vtype);
    if (vt == NULL || vt->tag != RefTag || itypeGetTypeDcl(((RefNode *)vt)->perm) != (INode *)uniPerm)
        return 0;
    uint32_t index = pathVar(var);
    if (pwHoldsUniway(pathVars[index].holds))
        return 0;
    return !loanShapeThroughVar(loan, index);
}

// The collection changed through the very name the borrow was taken by is the loan's own
// freezing, which reports it; another field of the same struct, through the same reference,
// is another collection (a borrow narrowed into an enum's variant freezes nothing, so a change
// of variant through the same name is for this check to report). Asked of each container's
// verdict alone (row 1019): one container's exemption says nothing of the next
static int pwShapeExempt(const ReshapeVerdict *verdict, uint32_t loan, Place *recvpl) {
    return (verdict->why == ReshapeReceiver || verdict->why == ReshapeReceiverUnseen) && recvpl
        && (((loanShapeFrozen(loan) || (loanUniqAlias(loan) && !loanIsAliased(loan)))
                && loanShapeSamePlace(loan, recvpl)) || loanShapeDisjoint(loan, recvpl));
}

// A call is made. Each marked loan is asked whether the call could reshape the
// collection it points into: reported at once if the borrow is handed to this very
// call or waits in flight for the call around it; otherwise a pending conflict for
// each variable holding it, fired when that variable is used again. The answer is
// the same for the loans of one type, so it is worked out once.
static void pwShapeCall(FnCallNode *call, FnDclNode *meth, Place *recvpl, PathSet **argsets, uint32_t nargs,
        uint32_t recvloan, PathSet *fnholds) {
    // No other name reaches the receiver: a local, a place reached through 'uni'
    // references only, or through a reference that holds only the exclusive
    // borrow of such a place (the temporary an operator changing its operand in
    // place borrows it through: 'text <- a, b')
    int recvunique = recvpl && !recvpl->owned && !recvpl->uniway
        && (!recvpl->shared || (recvpl->deref && pwHeldExcluding(recvpl, 0)));
    // What the call can reach of the function's own storage, and what its receiver can. A
    // 'mut' borrow of a local is an alias loan, so the local has other names (the source by
    // name, another borrow), but only ones the call is handed: a loan that points only into
    // locals is reached only by a call that reaches one of them.
    LoanReach reach;
    LoanReach recvreach;
    loanReachInit(&reach);
    loanReachInit(&recvreach);
    loanReachAdd(&reach, fnholds);
    for (uint32_t j = 0; j < nargs; ++j)
        loanReachAdd(&reach, argsets[j]);
    if (meth && nargs > 0)
        loanReachAdd(&recvreach, argsets[0]);
    INode *conts[4];
    INode *owners[4];
    int rus[4];
    int gvs[4];
    int sks[4];
    INode *ros[4];
    // The struct the receiver is a field of (a String held by value), the same for every loan asked
    // of this call; a loan is asked of it only where its own value is held by value in its owner
    INode *recvfield = meth && nargs > 0 ? pwReceiverFieldOwner(nodesGet(call->args, 0), 0) : NULL;
    ReshapeVerdict verdicts[4];
    uint8_t answers[4];
    uint32_t ncont = 0;
    for (uint32_t i = 0; i < loanShapeCount(); ++i) {
        uint32_t loan = loanShapeId(i);
        INode *cont = loanShapeContainer(loan);
        INode *owner = loanShapeOwner(loan);
        int local = loanShapeLocal(loan);
        if (local && !loanShapeReaches(loan, &reach))
            continue;
        // Is the receiver another name for what this loan points into? A local lent by a
        // 'mut' borrow has the name it was declared by
        int ru = recvunique;
        if (local && meth && loanShapeReaches(loan, &recvreach))
            ru = 0;
        // So too the receiver '*u' where the view was taken through a borrow of 'u'
        // ('&(**r)[0]' for 'r = &u'): the name 'u' is a second way to what it is into,
        // wherever that is, which a 'uni' reference's own name would not otherwise be
        if (meth && recvpl && recvpl->deref && loanShapeWayBorrows(loan, recvpl->var))
            ru = 0;
        VarDclNode *mine[3];
        int nmine = loanShapeRootVars(loan, mine);
        // An owner lent as the receiver of its own method (a trait object's, an owned closure
        // called) is asked as any argument is (reshapeAskVirtualRecv, row 1707 part B): what the receiver holds may lead back to the
        // owner, which the method then stores over ('t.task.run()'). Not where it cannot: an
        // owner held in a local's own storage, nothing there borrowing it back, or a unique
        // owner whose receiver holds no way back to one ('left.insert(v)')
        int ownrecv = loan == recvloan && reshapeIsOwner(cont);
        int sk = ownrecv && meth && nargs > 0
            && ((reshapeAskVirtualRecv ? loanShapeOwnStorage(loan) : (call->flags & FlagVDisp) != 0)
                || reshapeOwnerAbove(cont, iexpGetTypeDcl(nodesGet(call->args, 0))));
        int gv = loanShapeGlobalView(loan);
        // A call that is no named function (a function value, a virtual method) may be any function, a
        // library's that stores over this type through its private global among them (row 1616)
        if (!gv && loanShapeRecordView(loan)
                && ((call->flags & FlagVDisp) || !isNameUseNode(call->objfn)
                    || ((NameUseNode *)call->objfn)->dclnode == NULL || ((NameUseNode *)call->objfn)->dclnode->tag != FnDclTag))
            gv = 2;
        // A method lending a borrow from a place reached through this loan's own borrow ('view' in
        // 'gl.items[0].label.view()') reads through it: the call that lends is not a call that
        // writes. Anything made of the borrow afterwards is asked. A method called on such a place
        // that may itself store over the type through a global is asked as any call is
        if (gv && recvpl && pathSetHasLoan(pathVars[recvpl->var].holds, loan)) {
            uint32_t unsettled = shapeUnsettled;
            if (!reshapeCallWritesGlobal(call, cont))
                continue;
            // (an answer not settled yet counts as one that may: reshapeCall below asks again,
            // and has the walk made again at the end of type check)
            shapeUnsettled = unsettled;
        }
        // An argument that borrows a sibling field, a place apart from the loan's own, is a value this
        // function owns whole (reshapeCall's 'apart'); a method's receiver is asked as before
        // Only the first 16 arguments are looked at (CallNotes): a call with more falls back to what
        // the types say for the rest, which is the refusal, never an accept
        CallNotes notes;
        memset(&notes, 0, sizeof(notes));
        int noted = 0;
        int viavar = 0;     // ArgHeldOwn was granted because the argument is the one variable holding the loan (row 1164)
        for (uint32_t j = 0; j < nargs && j < CallNoteArgs; ++j) {
            INode *ba = nodesGet(call->args, j);
            // A '&uni' reference nothing else reaches, the receiver too: no view the caller holds is into it
            if (pwUniqueRefArg(loan, ba)) {
                notes.arg[j] |= ArgUniqueRef;
                noted = 1;
                continue;
            }
            if (j == 0 && meth) {
                // The receiver's own loan is its own; a view of the container it points at that
                // nothing but this receiver reference holds is no other name for it (reshapeCallBody)
                int elsewhere = 0;
                for (uint32_t m = 1; m < nargs; ++m) {
                    if (argsets[m] && pathSetHasLoan(argsets[m], loan))
                        elsewhere = 1;
                }
                int via = 0;
                if (loan != recvloan && !elsewhere && pwOwnHolder(loan, cont, ba, argsets[0], ba, pwNamedVar(ba), &via)) {
                    notes.arg[0] |= ArgHeldOwn;
                    noted = 1;
                    viavar |= via;
                }
                continue;
            }
            while (ba->tag == CastTag && !(ba->flags & FlagConvert))
                ba = ((CastNode *)ba)->exp;
            if (ba->tag == BorrowTag && loanShapeDisjointAt(loan, argsets[j], ba)) {
                notes.arg[j] |= ArgApart;
                noted = 1;
            }
            else if (ba->tag == BorrowTag && pwPlaceApart(loan, ba, cont, owner)) {
                notes.arg[j] |= ArgPlaceApart;
                noted = 1;
            }
            else if (loan != recvloan) {
                int via = 0;
                if (pwOwnHolder(loan, cont, nodesGet(call->args, j), argsets[j], NULL, pwNamedVar(ba), &via)) {
                    notes.arg[j] |= ArgHeldOwn;
                    noted = 1;
                    viavar |= via;
                }
            }
        }
        // A borrow that points only into locals is reached only through a loan of one of them: an
        // argument carrying none cannot, unless the function value called does. A raw pointer, which
        // no loan follows, is always asked
        if (local) {
            LoanReach fnreach;
            loanReachInit(&fnreach);
            loanReachAdd(&fnreach, fnholds);
            for (uint32_t j = 0; !loanShapeReaches(loan, &fnreach) && j < nargs && j < CallNoteArgs; ++j) {
                LoanReach argreach;
                loanReachInit(&argreach);
                loanReachAdd(&argreach, argsets[j]);
                if (iexpGetTypeDcl(nodesGet(call->args, j))->tag != PtrTag && !loanShapeReaches(loan, &argreach)) {
                    notes.arg[j] |= ArgUnreached;
                    noted = 1;
                }
            }
        }
        // A receiver no other name reaches, a reference that holds only borrows of locals ('text <- a,
        // b' borrows 'text' through a temporary): those locals are lent whole, as by '&mut text'
        if (meth && nargs > 0 && recvunique && recvpl->shared && recvpl->deref) {
            LoanReach held;
            loanReachInit(&held);
            loanReachAdd(&held, argsets[0]);
            if (!held.ext && !held.all && held.nroots > 0 && loanShapeApartFrom(loan, &held)) {
                notes.arg[0] |= ArgHeldAlone;
                noted = 1;
            }
        }
        if (loanShapeCallerOnly(loan)) {
            notes.calleronly = 1;
            noted = 1;
        }
        // A view from behind a trait object may be into what a shared owner held there reaches
        // (row 1707): nothing says the way to it passes none. Not for a call made on the view
        // itself ('cause.toText(out)' of Error.report), as a view held by its receiver alone is not
        // asked (pwOwnHolder)
        if (loanThroughSharedOwner(loan)
                || (loanUnseen(loan) && !(nargs > 0 && argsets[0] && pathSetHasLoan(argsets[0], loan)))) {
            notes.sharedpath = 1;
            noted = 1;
        }
        else if (local) {
            notes.localview = 1;
            noted = 1;
        }
        uint32_t c = 0;
        // The answer is the same for the loans of one type, unless the loan's own locals
        // (or what is noted of it) change what it is
        INode *ro = owner ? (loanShapeOwnerByValue(loan) ? recvfield : NULL) : recvfield;
        // (a loan asked of references at its own collection and the structs holding it is not kept for
        // another, whatever its type)
        INode **dset = loanShapeDirect(loan);
        while (c < ncont && (conts[c] != cont || owners[c] != owner || ros[c] != ro || rus[c] != ru || gvs[c] != gv
                || sks[c] != sk || local || nmine || noted || dset))
            ++c;
        if (c == ncont) {
            if (ncont == 4) {
                // More types than the cache keeps: worked out afresh, not kept
                c = 3;
                ncont = 3;
            }
            conts[c] = cont;
            owners[c] = owner;
            ros[c] = ro;
            rus[c] = ru;
            gvs[c] = gv;
            sks[c] = sk;
            uint32_t unsettled = shapeUnsettled;
            reshapeDirectPending(dset);
            answers[c] = (uint8_t)reshapeCall(call, meth, ru, cont, owner, ro, gv, &verdicts[c], mine, nmine, sk, noted ? &notes : NULL);
            reshapeDirectPending(NULL);
            // A body this leans on is not checked yet: the verdict waits for the
            // walk made again at the end of type check
            if (shapeUnsettled != unsettled && !flowWalkFinal) {
                flowShapeRetry = 1;
                answers[c] = 0;
            }
            ncont = c + 1;
            if (local || nmine || noted || dset)
                rus[c] = -1;       // not kept for another loan
        }
        ReshapeVerdict verdict = verdicts[c];
        int answer = answers[c];
        // The exemption below is per container (row 1019): an answer it drops goes on to ask the next
        if (answer && pwShapeExempt(&verdict, loan, recvpl))
            answer = 0;
        // From behind a trait object: asked too of every collection, enum or owner this call
        // reaches that could hold what the borrow points at
        PwUnseen *unseen = (PwUnseen *)loanUnseen(loan);
        if (!answer && unseen) {
            INode **ucont;
            uint32_t nucont = pwUnseenConts(call, unseen, &ucont);
            for (uint32_t u = 0; u < nucont && !answer; ++u) {
                uint32_t unsettled = shapeUnsettled;
                // (not where what the borrow points at is something no global holds: loanNoGlobalHolds)
                int ugv = gv ? gv : (!loanHasNoHolder(loan) && reshapeMutGlobalsReach(ucont[u])) ? 2 : 0;
                answer = reshapeCall(call, meth, ru, ucont[u], NULL, recvfield, ugv, &verdict, mine, nmine, 0,
                    noted ? &notes : NULL);
                if (shapeUnsettled != unsettled && !flowWalkFinal) {
                    flowShapeRetry = 1;
                    answer = 0;
                }
                if (answer && pwShapeExempt(&verdict, loan, recvpl))
                    answer = 0;
            }
        }
        // Row 1164: the argument is the variable that holds the loan, taken for the argument itself (ArgHeldOwn)
        // and answered "no". It is the argument for the rule only if the call is the variable's last use: asked
        // as before, a "yes" is pended on the holders, the variable, and a later use of it fires it (loanUse),
        // as it does for any variable holding a borrow across a call. No later use, nothing fires
        int pendonly = 0;
        if (!answer && viavar) {
            CallNotes held = notes;
            int rest = held.calleronly | held.sharedpath;
            for (uint32_t j = 0; j < CallNoteArgs; ++j) {
                held.arg[j] &= (uint8_t)~ArgHeldOwn;
                rest |= held.arg[j];
            }
            ReshapeVerdict hv;
            uint32_t unsettled = shapeUnsettled;
            int ask = reshapeCall(call, meth, ru, cont, owner, ro, gv, &hv, mine, nmine, sk, rest ? &held : NULL);
            if (shapeUnsettled != unsettled && !flowWalkFinal) {
                flowShapeRetry = 1;
                ask = 0;
            }
            if (ask) {
                answer = 1;
                verdict = hv;
                pendonly = 1;
            }
        }
        if (!answer)
            continue;
        // The collection changed through the very name the borrow was taken by is
        // the loan's own freezing, which reports it; another field of the same
        // struct, through the same reference, is another collection
        // (a borrow narrowed into an enum's variant freezes nothing, so a change of
        // variant through the same name is for this check to report)
        if (pwShapeExempt(&verdict, loan, recvpl))
            continue;
        Name *callee = verdict.callee ? verdict.callee->namesym : NULL;
        // The borrow handed to this very call, beside whatever could reshape its collection
        int own = 0;
        for (uint32_t j = 0; (loan != recvloan || ownrecv) && j < nargs; ++j) {
            if (argsets[j] && pathSetHasLoan(argsets[j], loan))
                own = 1;
        }
        if (!pendonly && (own || loanShapeInFlight(loan)))
            loanShapeNow((INode *)call, loan, verdict.why, callee);
        else
            loanShapePend((INode *)call, loan, verdict.why, callee);
    }
}

// The reference narrowed out of the borrow a 'match &s' made itself of a place reached
// as 'uni' (FlagNarrowOwnBorrow): that borrow freezes the place against its own name,
// so nothing changes the variant unless a 'mut' borrow of the place is held, which is
// one more name for it. Returns that borrow's loan, or 0 for none.
static uint32_t pwNarrowAliased(CastNode *cast) {
    VarDclNode *hidden = pwNamedVar(cast->exp);
    if (hidden == NULL)
        return 0;
    return loanMutAliasOf(pathVars[pathVar(hidden)].holds);
}

// A reference narrowed from an enum to one of its variants, through a reference other
// references share (castSumNarrows): the collection rule applies. It is a borrow of
// the place the enum is reached by, held by whatever holds the narrowed reference, and
// marked: every call made, and every store over a value that holds the enum, while it
// is held asks whether it could change which variant the enum holds (pwShapeCall,
// pwShapeStore). It freezes nothing: the enum may be read and its fields written, by
// this name or another, as a collection may; only a change of variant is refused, by
// whichever name, and only if the narrowed reference is used afterwards. 'alias' is the
// loan of the 'mut' borrow that is the other name beside a match's own borrow, else 0.
static PathSet *pwNarrowShared(CastNode *cast, uint32_t alias) {
    Place pl;
    PathSet *base;
    if (!pwThrough(&cast->exp, &pl, &base, 0))
        return base;
    INode *fromtype = iexpGetTypeDcl(cast->exp);
    INode *sum = itypeGetTypeDcl(((RefNode *)fromtype)->vtexp);
    INode *perm = ((RefNode *)iexpGetTypeDcl((INode *)cast))->perm;
    uint32_t loan = 0;
    PathSet *holds = pwLend((INode *)cast, &pl, perm, loanBorrowAccess(perm), &loan);
    if (loan && pl.shwrite) {
        // A hidden variable holding the one borrow of the enum ('match &mut m.a'): the
        // enum is where that borrow is, which another field of 'm' is not
        if (pl.deref && pl.nsteps == 0)
            loanShapeSource(loan, pathVars[pl.var].holds);
        if (alias)
            loanShapeAliasBy(loan, alias);
        pwShapeBorrow(&pl, loan, sum);
        // A place in a 'var' global is asked of every call, which may write the global by its
        // name (reshapeCall's 'globalview'), as a collection borrowed from one is (pwShapeLent):
        // 'match &gl' is the one name this function has, and not the only name there is
        if (loanPlaceInGlobal(&pl))
            loanShapeMark(loan, sum);
    }
    if (loan && loanShapeContainer(loan) == NULL) {
        loanShapeRefView(loan, sum);
        // Narrowed from a reference to what a 'uni' one borrows ('let x = &*r; match x'): the
        // loan 'x' holds of '*r' is a view too
        if (pl.deref)
            loanShapeRefViews(pathVars[pl.var].holds, sum);
    }
    return holds;
}

// A test, or a store of a variant, narrowed the name 'var' itself ('if s is Circle'): no
// node converts anything, so nothing holds a narrowed reference. The name freezes nothing,
// and a change by it ends the narrowing ('s = v'), but a 'mut' borrow of the enum, or of the
// reference it is reached through, held here is one more name for it. Then a loan like that
// of a reference narrowed into a variant (pwNarrowShared) is held by a stand-in for the
// name, which each member of the variant named on it uses, and what is borrowed through one
// carries (pwLend). Where the name is a reference and the 'mut' borrow is of the variable
// itself ('&mut p'), it can point the name elsewhere as well ('*r = other'), so the
// stand-in holds a second loan, of the variable, marked with the reference's type as an
// owner's is: a store of such a reference over it, or a call that may, is a change too.
// Only the name's uses meet that one (pwNarrowCarried). A shared reference's name is read
// through a copy of the reference, which is followed as a narrowed reference (pwNarrowShared),
// so its stand-in holds only the loan of the variable, which the making of the copy uses
// (pwNarrowCopy). 'keep': the narrowing rests on earlier tests too, whose loans stay
static void pwNarrowName(INode *site, VarDclNode *var, int keep) {
    if (!pathLoans)
        return;
    uint32_t index = pathVar(var);
    Place pl = { index, 0, 0 };
    Place self = { index, 0, 0 };
    INode *type = itypeGetTypeDcl(var->vtype);
    INode *reftype = NULL;
    if (type->tag == RefTag) {
        pl.deref = 1;
        reftype = type;
        type = itypeGetTypeDcl(((RefNode *)type)->vtexp);
    }
    int shared = site->tag == IsTag && (site->flags & FlagNarrowShared);
    uint32_t alias = shared ? 0 : loanMutAliasAt(&pl);
    // (a borrow of the variable itself is among those 'pl' finds)
    uint32_t repoint = reftype ? loanMutAliasAt(&self) : 0;
    uint32_t stand = pathVars[index].narrow;
    if (!alias && !repoint && !stand)
        return;
    if (!stand) {
        VarDclNode *dcl = newVarDclFull(var->namesym, VarDclTag, var->vtype, (INode *)immPerm, NULL);
        inodeLexCopy((INode *)dcl, site);
        dcl->scope = 2;
        dcl->flowtracked = 1;
        stand = pathVar(dcl);
        pathVars[stand].holder = 1;
        pathVars[stand].tracked = 0;
        pathVars[stand].dies = 0;
        pathVars[stand].narrowed = 1;
        pathVars[index].narrow = stand;
    }
    PathSet *holds = keep ? pathVars[stand].holds : NULL;
    PathSet *pending = keep ? pathVars[stand].pending : NULL;
    uint32_t loan = alias ? loanNarrowName(site, &pl, alias, 0) : 0;
    if (loan) {
        // (its roots are read from what 'var' holds, where it is a reference)
        loanShapeMark(loan, type);
        holds = pathSetAdd(holds, loan);
    }
    loan = repoint ? loanNarrowName(site, &self, repoint, 1) : 0;
    if (loan) {
        loanShapeMark(loan, reshapeOwnerCont(reftype));
        holds = pathSetAdd(holds, loan);
    }
    pathSetFacts(stand, holds, pending);
}

// A store over a field of the container itself ('r.buf = String()' while a borrow into 'r's own
// storage is held), where the field holds something that owns storage (a collection, or a struct,
// array, tuple or owning reference holding one: shapeStoredShaping): the old value is freed, the very storage the borrow may be into. The container
// may be the trait a virtual reference names, then the field is of a type declaring it
static int pwStoreOverField(INode *lval, INode *cont) {
    INode *stored = iexpGetTypeDcl(lval);
    if (stored == NULL || !shapeStoredShaping(stored) || cont->tag != StructTag)
        return 0;
    // An element of a collection or array the container holds in a field ('r.items[0] = ..'): the
    // old element is freed in place, as a field of that type would be, so the field is asked of
    INode *place = lval;
    while (place->tag == CastTag && !(place->flags & FlagConvert))
        place = ((CastNode *)place)->exp;
    place = reshapeUnborrow(place);
    INode *under = place->tag == DerefTag ? ((StarNode *)place)->vtexp : place;
    int indexed = 0;
    if (under->tag == ArrIndexTag) {
        indexed = 1;
        place = ((FnCallNode *)under)->objfn;
    }
    else if (under->tag == FnCallTag && ((FnCallNode *)under)->args && ((FnCallNode *)under)->args->used > 0) {
        // a collection's index method, handed the collection it indexes
        indexed = 1;
        place = nodesGet(((FnCallNode *)under)->args, 0);
    }
    INode *owner = pwReceiverFieldOwner(place, !indexed);
    if (owner == NULL || owner->tag != StructTag)
        return 0;
    return owner == cont || itypeIsSame(owner, cont)
        || ((cont->flags & TraitType) && !(owner->flags & TraitType) && !reshapeIsSum(cont)
            && structDeclaresTraitTree((StructNode *)owner, (StructNode *)cont, 0));
}

// ---- Releases ------------------------------------------------------------------
// A value's death, and a region's hook, run code that no call node names: each is
// asked of every marked loan what a written call of that code would be (reshapeDeath,
// reshapeHook), at the store over the value, its scope's end, the statement's end for
// a temporary, 'mem.finalize' and the allocation or copy itself

// Does this variable hold a value here that its end releases? A match's binding by
// value names storage that is not its own
static int pwHoldsDyingAny(uint32_t index) {
    PathVar *pv = &pathVars[index];
    VarDclNode *var = pv->var;
    if (!pathLoans || pv->temp || (var->flags & FlagStatic) || flowMatchBound((INode *)var))
        return 0;
    return !pv->tracked || (pv->state & (DropWhole | DropHollow));
}

static int pwHoldsDying(uint32_t index) {
    return loanShapeCount() != 0 && pwHoldsDyingAny(index);
}

// The same at the end of its scope or at a 'return'. A variable this walk does not
// track has no state to say it was moved from: flow, which has walked the whole body,
// lists no release of one handed on at every exit (VarLendReleased), as the callee
// record reads it (siVarDeath). A store over the variable is not asked this way: it
// releases the old value though no exit may
static int pwDiesAtExitAny(uint32_t index) {
    PathVar *pv = &pathVars[index];
    return pwHoldsDyingAny(index) && (pv->tracked || (pv->var->flowlend & VarLendReleased));
}

static int pwDiesAtExit(uint32_t index) {
    return loanShapeCount() != 0 && pwDiesAtExitAny(index);
}

static int pwAnyHook(ShapeDeath *death, void *ctx) {
    (void)death;
    (void)ctx;
    return 1;
}

// What a refusal names: 'Guard.final'
static Name *pwReleaseName(FnDclNode *fn) {
    if (fn == NULL)
        return NULL;
    INode *owner = inodeGetOwner((INode *)fn);
    Name *member = fn->namesym == enumFinalName ? finalName : fn->namesym;
    if (owner == NULL || owner->tag != StructTag || ((StructNode *)owner)->namesym == NULL)
        return member;
    char buf[200];
    snprintf(buf, sizeof(buf), "%s.%s", &((StructNode *)owner)->namesym->namestr, &member->namestr);
    return nametblFind(buf, strlen(buf));
}

// A release asked of these loans alone, or of every one (NULL)
static PathSet *pwOnlyLoans = NULL;

// The deaths of one dying value in the order they run (its own 'final', then its fields' in the
// order declared), asked of one loan the value holds: a death that reshapes the loan's container,
// and a later one that may read a borrow the value holds, which then reads what the first changed
typedef struct {
    INode *cont;
    INode *owner;
    int local;
    int globalview;
    int own;                    // the loan points into the dying variable's own storage: no container is named
    int reshaped;               // an earlier death reshapes 'cont'
    ReshapeVerdict first;       // that death
    Name *reader;               // the later death that reads
} PwDeathOrder;

static int pwDeathOrderFn(ShapeDeath *death, void *vc) {
    PwDeathOrder *c = (PwDeathOrder *)vc;
    if (c->reshaped) {
        // Code the type does not show may read anything; a generator's frame is walked as its locals
        if (death->kind == DeathVirtual || (death->kind == DeathFinal && itypeDropReadsBorrow(death->self))) {
            c->reader = death->kind == DeathFinal ? pwReleaseName(death->final) : NULL;
            return 1;
        }
        return 0;
    }
    ReshapeVerdict verdict;
    if (c->own ? (verdict.why = ReshapeDeath, verdict.callee = death->final, reshapeDeathOwn(death))
            : reshapeDeathOne(death, c->cont, c->owner, c->local, c->globalview, &verdict)) {
        c->reshaped = 1;
        c->first = verdict;
    }
    return 0;
}

// A variable dies holding a borrow into its own storage (a field borrowing what another field owns):
// its parts die in order, so one whose 'final' reshapes that storage and a later one that may read
// the borrow is a use after the change, which no other holder is there to be pending on. The loan
// need not be marked for the shape check (a local's own place is frozen against its name's writes,
// not against its own code)
static void pwSelfBorrowDeath(uint32_t index, PathSet *held) {
    if (held == NULL || !pwDiesAtExitAny(index))
        return;
    VarDclNode *var = pathVars[index].var;
    if (!shapeDeathRuns(var->vtype))
        return;
    for (uint32_t i = 0; i < held->cnt; ++i) {
        if (!loanOwnPlace(held->ids[i], index))
            continue;
        PwDeathOrder order = { NULL, NULL, 0, 0, 1, 0, { ReshapeNot, NULL }, NULL };
        uint32_t unsettled = shapeUnsettled;
        int conflict = shapeEachDeath(var->vtype, pwDeathOrderFn, &order);
        if (shapeUnsettled != unsettled && !flowWalkFinal) {
            flowShapeRetry = 1;
            return;
        }
        if (conflict) {
            loanSelfDeath((INode *)var, held->ids[i], pwReleaseName(order.first.callee), order.reader);
            return;
        }
        return;     // the walk does not depend on which loan
    }
}

// 'type' is what dies, or, for a hook, the reference type made or copied; 'holds', what
// the dying value carries
static void pwShapeReleased(INode *site, INode *type, int hook, PathSet *holds) {
    if (!pathLoans || loanShapeCount() == 0 || type == NULL || type == unknownType)
        return;
    if (hook != PwDeath ? !shapeEachHook(type, hook == PwHookCopy, pwAnyHook, NULL) : !shapeDeathRuns(type))
        return;
    LoanReach reach;
    loanReachInit(&reach);
    loanReachAdd(&reach, holds);
    for (uint32_t i = 0; i < loanShapeCount(); ++i) {
        uint32_t loan = loanShapeId(i);
        if (pwOnlyLoans && !pathSetHasLoan(pwOnlyLoans, loan))
            continue;
        // A borrow that points only into locals is reached only by what carries a loan of one
        if (hook == PwDeath && loanShapeLocal(loan) && !loanShapeReaches(loan, &reach))
            continue;
        INode *cont = loanShapeContainer(loan);
        VarDclNode *mine[3];
        int nmine = loanShapeRootVars(loan, mine);
        int gv = loanShapeGlobalView(loan);
        ReshapeVerdict verdict;
        uint32_t unsettled = shapeUnsettled;
        reshapeDirectPending(loanShapeDirect(loan));
        int answer = hook != PwDeath ? reshapeHook(type, hook == PwHookCopy, cont, gv, &verdict)
            : reshapeDeath(type, cont, loanShapeOwner(loan), nmine > 0, gv, &verdict);
        reshapeDirectPending(NULL);
        // From behind a trait object: asked of each container what dies reaches
        PwUnseen *unseen = (PwUnseen *)loanUnseen(loan);
        if (!answer && unseen && hook == PwDeath) {
            INode **ucont;
            uint32_t nucont = pwUnseenTypeConts(type, unseen, &ucont);
            for (uint32_t u = 0; u < nucont && !answer; ++u) {
                // (not where what the borrow points at is something no global holds: loanNoGlobalHolds)
                int ugv = gv ? gv : (!loanHasNoHolder(loan) && reshapeMutGlobalsReach(ucont[u])) ? 2 : 0;
                answer = reshapeDeath(type, ucont[u], NULL, nmine > 0, ugv, &verdict);
            }
        }
        // A body this leans on is not checked yet: the verdict waits for the walk
        // made again at the end of type check
        if (shapeUnsettled != unsettled && !flowWalkFinal) {
            flowShapeRetry = 1;
            continue;
        }
        // Inside one value the deaths run in order: a field's 'final' that reshapes the loan's
        // container, then a later death that reads a borrow the value holds, is a conflict now (the
        // holder's own death is no later use for the walk across variables to find)
        // From behind a trait object, each container what dies reaches is asked as well
        if (answer && hook == PwDeath && pathSetHasLoan(holds, loan)) {
            INode **ucont = NULL;
            uint32_t nucont = unseen ? pwUnseenTypeConts(type, unseen, &ucont) : 0;
            int conflict = 0, retry = 0;
            PwDeathOrder order;
            for (uint32_t u = 0; u <= nucont && !conflict; ++u) {
                INode *c = u == 0 ? cont : ucont[u - 1];
                int cgv = u == 0 || gv ? gv : (!loanHasNoHolder(loan) && reshapeMutGlobalsReach(c)) ? 2 : 0;
                order = (PwDeathOrder){ c, u == 0 ? loanShapeOwner(loan) : NULL, nmine > 0, cgv, 0, 0, { ReshapeNot, NULL } };
                unsettled = shapeUnsettled;
                conflict = shapeEachDeath(type, pwDeathOrderFn, &order);
                if (shapeUnsettled != unsettled && !flowWalkFinal)
                    retry = 1, conflict = 0;
            }
            if (retry) {
                flowShapeRetry = 1;
                continue;
            }
            if (conflict) {
                loanShapeNow(site, loan, order.first.why, pwReleaseName(order.first.callee));
                continue;
            }
        }
        if (!answer)
            continue;
        // The dying value's own borrow dies with it: asked of what else holds the loan,
        // which the caller has taken the value out of ('drain' putting its list back)
        Name *name = pwReleaseName(verdict.callee);
        if (loanShapeInFlight(loan))
            loanShapeNow(site, loan, verdict.why, name);
        else
            loanShapePend(site, loan, verdict.why, name);
    }
}

static void pwTempDies(INode *site, INode *type, PathSet *holds) {
    if (!pathLoans || type == NULL || type == unknownType || !shapeDeathRuns(type))
        return;
    if (ndyings == dyingcap)
        dyings = (PwDyingTemp *)pathGrow(dyings, &dyingcap, sizeof(PwDyingTemp));
    dyings[ndyings].site = site;
    dyings[ndyings].type = type;
    dyings[ndyings].holds = holds;
    if (ntemps == tempcap)
        temps = (uint32_t *)pathGrow(temps, &tempcap, sizeof(uint32_t));
    temps[ntemps++] = PwTempDying | ndyings++;
}

static void pwTempRelease(uint32_t entry) {
    PwDyingTemp *dying = &dyings[entry];
    pwShapeReleased(dying->site, dying->type, PwDeath, dying->holds);
}

// A store over 'lval', or one side of a swap, while borrows into a shape-changing value
// are held through paths others share (reshapeStoreHits): the whole of a collection or
// an enum stored over, an owning element of a collection replaced ('m[0] = s' frees the
// bytes of the old String a view was taken of), through some other name. The place
// 'pl' is NULL where the walk does not follow it (an element reached by a call). The
// loan's own place is the loan's freezing where it freezes, and a part of the same root
// that diverges from it is another value; a store by a name the walk cannot tell from
// the loan's is taken to be another
static void pwShapeStore(INode *lval, Place *pl) {
    // A local stored over has no other name -- but for a loan that points into it, which a
    // 'mut' borrow of it is (it is an alias loan: the local is not frozen against a store)
    int uniquecont = reshapeUniqueLocal(lval);
    LoanReach reach;
    loanReachInit(&reach);
    if (pl) {
        // What a 'uni' reference points at is reached by that reference and nothing else,
        // unless the reference was itself read through a borrowed one ('**m', 'far'): then
        // the store lands in what that one borrows, which the root variable's loans say, as
        // they do for a shared path. There the root's own storage is not what is stored in. So
        // too where the 'uni' reference was read from where others may write ('**o', Place.uniway)
        if (pl->deref && (pl->shared || pl->far || pl->uniway))
            loanReachAdd(&reach, pathVars[pl->var].holds);
        if (!pl->deref || !pl->shared)
            loanReachRoot(&reach, pl->var);
    }
    for (uint32_t i = 0; i < loanShapeCount(); ++i) {
        uint32_t loan = loanShapeId(i);
        int local = loanShapeLocal(loan);
        // (a local owning reference is its own place only to a loan into what an owner frees)
        int unique = uniquecont || (reshapeIsOwner(loanShapeContainer(loan)) && reshapeUniqueLocalOf(lval, loanShapeContainer(loan)));
        if (unique && !(local && pl && loanShapeReaches(loan, &reach)))
            continue;
        // A store that reaches only other locals cannot change what the loan points into
        if (local && pl && !loanShapeReaches(loan, &reach))
            continue;
        PwUnseen *unseen = (PwUnseen *)loanUnseen(loan);
        if (!reshapeStoreHits(lval, loanShapeContainer(loan)) && !pwStoreOverField(lval, loanShapeContainer(loan))
                && !(unseen && pwUnseenStoreHits(lval, unseen)))
            continue;
        if (pl && (loanShapeDisjoint(loan, pl) || (loanShapeFrozen(loan) && !loanShapeIsCaller(loan) && loanShapeSamePlace(loan, pl))))
            continue;
        if (loanShapeInFlight(loan))
            loanShapeNow(lval, loan, ReshapeStore, NULL);
        else
            loanShapePend(lval, loan, ReshapeStore, NULL);
    }
}

static int pwTieSpell(FnDclNode *fn, VarDclNode **tied, uint32_t ntied, int resultlife, int resultstatic,
        char *out, size_t size);

// The function a call names, when its signature names no lifetime yet has more than
// one borrow in it and a result that carries one: the unannotated rule ties
// the result to every one of them, which a refusal then says (loanTiedBy)
static FnDclNode *pwTiedCallee(FnCallNode *call) {
    if (!isNameUseNode(call->objfn))
        return NULL;
    INode *dcl = ((NameUseNode *)call->objfn)->dclnode;
    if (dcl == NULL || dcl->tag != FnDclTag)
        return NULL;
    FnDclNode *fn = (FnDclNode *)dcl;
    FnSigNode *sig = (FnSigNode *)fn->vtype;
    if (sig == NULL || sig->tag != FnSigTag || sig->lifenamed || fn->srcp == NULL
            || !itypeCarriesEndingBorrow(sig->rettype))
        return NULL;
    uint32_t borrows = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(sig->parms, cnt, nodesp)) {
        if (itypeCarriesEndingBorrow(((VarDclNode *)*nodesp)->vtype))
            ++borrows;
    }
    return borrows > 1 ? fn : NULL;
}

// What a raw pointer made from a borrow carries: raw pointers carry no lifetime
// (Jon, 18 Nov; references-and-regions.md), so it holds no loan of the place the
// borrow points at (the near one), only what that place holds in turn (the far
// ones, made near: what is read through the pointer). A store through it is
// checked by the place's type, as before
static PathSet *pwPointerOf(PathSet *carried) {
    return pathSetRemake(carried, RemakePointees, 0, 0xFFFFFFFFu);
}

// A call: the function reference it calls through, then each argument in
// order, each carrying its loans in flight until the call is made. A borrow
// the call returns (or a value holding one) carries every argument's loans --
// Cone's rule for an unannotated signature is that every borrow in it shares
// one lifetime (mem-lifetimes.html) -- so a borrow a method returns keeps its
// receiver loaned while it is used. Where the signature names lifetimes, it
// carries of each argument what the result may hold (pwArgCarries): all of
// it, where its parameter's own lifetime flows to one the result holds; only
// what its reference points at holds, by slot, where only that does
// ('c.next()' for 'next(self: &mut) Option[&'a R]' in 'Cursor['a]' carries
// what 'c' holds, not 'c'); or nothing. An argument for a ''static' parameter
// may carry no loan but of a global. A container declaring a no-loan kind
// ('NoLoanMut', an arena; 'NoLoanRead', for a read-only borrow) lends with no
// loan on it: its receiver's place gets only a pin, which forbids moving,
// replacing or ending it.
// ---- A result borrowed from what an argument reaches through a shared owner --------
//
// A function handed '&o', 'o' an 'Rc[mut, List]', may return a borrow of an element: its
// signature says the result comes from the argument, and the argument's loan is of the
// handle 'o' alone, which another holder of the same 'Rc' stores over without touching. A
// borrow written in place ('&(*o)[0]') is marked for the shape check with the containers it
// is into, so the call's result is given the same, worked out from the parameter's type:
// every container (a collection, an enum, an owner) reached past a shared owner that could
// hold what the result points at.
//
// A virtual call's receiver is behind a trait, which names no fields, so its type says
// nothing of what is reached. The result is then given one more loan, marked for the trait,
// which holds what the result may point at (PwUnseen): a store or a call is asked of every
// container it could free that holds one of those.
//
// A trait object a function is handed, or one held in what is handed, is judged by its
// trait's signature, as the call is by its own: its public fields, whose types are known and
// walked as a struct's are, and its public methods (for a callable, what it returns). Where
// a method can hand out something the result could point at, by what it returns or what it
// writes through a reference it is handed, the result is given the same unseen loan.
//
// A downcast of a trait object
//
// A caller can't see what a downcast in the callee reaches, so the body is checked: a borrow
// that passed a shared owner from a narrowed trait object may not leave the function unless
// the trait's methods or fields could give it (pwHiddenLeaves). The narrowed value is marked
// at the downcast, and so is what a call gives back, as its result or stored through another
// argument, from a trait object where neither the trait's signature nor the parameter's type
// shows it ('downcastRef'), since the callee must have downcast

#define PwReachMax 24
#define PwReachTraits 4

// A type walked, with what it was walked for: so that a type that holds itself ends
typedef struct {
    INode *type;
    INode *cont;
    uint8_t how;
} PwReachAt;

typedef struct {
    INode *targets[PwReachMax];     // what the result's borrows may point at
    int ntargets;
    int any;                        // anything: a borrow of a trait, or more types than are kept
    INode *traits[PwReachTraits];   // the traits those borrows point at
    int ntraits;
    int anything;                   // 'any' for more than those traits say
    int byglobal;                   // walking a global's type: could it hold what is borrowed?
    uint32_t nconts;                // the containers found, in 'pwReachConts'
    uint32_t npar;                  // the collections walked, with the struct holding each by value, in 'pwReachPars'
    uint32_t ndup;                  // the structs walked again by another way, in 'pwReachDups'
    int dupover;                    // more of them than are kept
    uint32_t nseen;                 // the types walked, in 'pwReachSeen'
    int visits;                     // types visited by the walks that keep no record of them
    INode *unseen;                  // a trait object owned on the way, whose contents no type names
    int owned;                      // follow only what a value holds and owns, not what it borrows
    int ownblock;                   // a collection's block is its own: no borrow a value holds points at a slot of it
    INode *handed;                  // a trait object met whose methods can hand out a target
    INode *met[PwReachTraits];      // the trait objects met
    int nmet;
    int metuniq[PwReachTraits];     // each only met as an object the argument alone owns (pwTraitGivesAll)
    int offered;                   // asking what a trait offers a downcast: a 'str' and a 'u8' are apart
    int handedmatched;              // 'handed' hands a target only by a 'str' and a 'u8' being matched
} PwReach;

struct PwUnseen {
    INode *targets[PwReachMax];
    int ntargets;
    int any;
    INode *traits[PwReachTraits];
    int ntraits;
    int anything;
};

#define PwReachVisits 4096
// The struct types pwNoGlobalHolds looks into before it answers that one could
#define PwHoldSeen 256

// The lists one walk fills, kept for the next: neither is cut short, or a container past
// the end of it would go unmarked
static PwReachAt *pwReachSeen = NULL;
static uint32_t pwReachSeenCap = 0;
static INode **pwReachConts = NULL;
static uint32_t pwReachContCap = 0;

// For each collection a walk entered, the struct that holds it by value (NULL where it was
// entered at the top, or through an owning reference, an array, a tuple or an enum; 'pwParAmbig'
// where it was entered more than one way). A view of what a collection holds is into a collection
// that struct holds, so a call reaches it by reaching that struct or a reference pointing at the
// collection itself (loanShapeOwnerSet); the same collection type held by another struct is
// another value (row 1042)
//
// Beside it, the structs held by value on the way from the walk's first struct (the lent one) to
// each collection (pwChain): a by-value collection is reached by a reference at it or at one of
// them, or by reaching the lent struct (asked of the receiver's own loan); reached any other way
// (an owning reference, an array, a tuple, an enum, a trait) it is 'typeonly'
#define PwChainMax 12
typedef struct {
    INode *cont;
    INode *parent;
    INode *root;                // the first struct of every by-value way found to it
    INode *set[PwChainMax];     // the structs between the root and it, over those ways
    uint8_t nset;
    uint8_t typeonly;
} PwPar;
// A struct the walk met again by a way of another chain: what it holds is reached by that chain too
typedef struct {
    INode *type;
    INode *root;
    INode *chain[PwChainMax];
    int n;
    int broken;
} PwDup;
#define PwDupMax 64
static PwDup pwReachDups[PwDupMax];
static INode *pwChain[PwChainMax];
static int pwChainN = 0;
static int pwChainBroken = 0;
static PwPar *pwReachPars = NULL;
static uint32_t pwReachParCap = 0;
static INode *pwReachParent = NULL;     // the struct whose by-value fields are being walked
static char pwParAmbigMark;
#define pwParAmbig ((INode *)&pwParAmbigMark)

static void pwReachTarget(PwReach *r, INode *type) {
    for (int i = 0; i < r->ntargets; ++i) {
        if (itypeIsSame(r->targets[i], type))
            return;
    }
    if (r->ntargets == PwReachMax)
        r->any = r->anything = 1;
    else
        r->targets[r->ntargets++] = type;
}

// A borrow the result holds points at a trait: at a value of some type that is one
static void pwReachAnyOf(PwReach *r, INode *trait) {
    r->any = 1;
    if (trait == NULL || trait->tag != StructTag || !(trait->flags & TraitType)) {
        r->anything = 1;
        return;
    }
    for (int i = 0; i < r->ntraits; ++i) {
        if (r->traits[i] == trait)
            return;
    }
    if (r->ntraits == PwReachTraits)
        r->anything = 1;
    else
        r->traits[r->ntraits++] = trait;
}

// Could a value of 'type' be what a reference to 'trait' points at? It says it is one, or it
// has a member of every name the trait's vtable has a slot for, as a type that never says so
// may still be made a virtual reference to the trait (no default applies to it). A trait whose
// vtable is not yet made is asked of its fields and the methods with no body, which fewer
// types lack
static int pwMayBe(INode *type, INode *trait) {
    if (type->tag != StructTag)
        return 0;
    // (another open trait, as a plain reference's referent, stands for any type)
    if ((type->flags & TraitType) && !reshapeIsSum(type))
        return 1;
    StructNode *st = (StructNode *)type;
    StructNode *tr = (StructNode *)trait;
    if (structDeclaresTraitTree(st, tr, 0))
        return 1;
    INode **nodesp;
    uint32_t cnt;
    if (tr->vtable) {
        for (nodesFor(tr->vtable->methfld, cnt, nodesp)) {
            Name *name = (*nodesp)->tag == FnDclTag ? ((FnDclNode *)*nodesp)->namesym : ((FieldDclNode *)*nodesp)->namesym;
            if (name && namespaceFind(&st->namespace, name) == NULL)
                return 0;
        }
        return 1;
    }
    for (nodelistFor(&tr->fields, cnt, nodesp)) {
        if (namespaceFind(&st->namespace, ((FieldDclNode *)*nodesp)->namesym) == NULL)
            return 0;
    }
    for (nodelistFor(&tr->nodelist, cnt, nodesp)) {
        FnDclNode *meth = (FnDclNode *)*nodesp;
        if ((*nodesp)->tag == FnDclTag && (meth->flags & FlagMethFld) && meth->value == NULL
                && meth->namesym && namespaceFind(&st->namespace, meth->namesym) == NULL)
            return 0;
    }
    return 1;
}

// The types the borrows a result of 'type' holds may point at
static void pwReachTargets(PwReach *r, INode *type, int depth) {
    type = itypeGetTypeDcl(type);
    if (type == NULL || depth > 5)
        return;
    if (++r->visits > PwReachVisits) {
        r->any = r->anything = 1;
        return;
    }
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag: {
        INode *to = itypeGetTypeDcl(((RefNode *)type)->vtexp);
        if (pwIsBorrowed(type)) {
            // A trait, or a trait object: whatever implements it
            if (type->tag == VirtRefTag || (to->tag == StructTag && (to->flags & TraitType) && !reshapeIsSum(to)))
                pwReachAnyOf(r, to);
            else
                pwReachTarget(r, to);
        }
        pwReachTargets(r, to, depth + 1);
        break;
    }
    case ArrayTag:
        pwReachTargets(r, arrayElemType(type), depth + 1);
        break;
    case PtrTag:
        // A raw pointer a struct that carries borrows holds ('List[&i32]''s block,
        // or a view a library makes of one)
        pwReachTarget(r, itypeGetTypeDcl(((StarNode *)type)->vtexp));
        pwReachTargets(r, ((StarNode *)type)->vtexp, depth + 1);
        break;
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp))
            pwReachTargets(r, *nodesp, depth + 1);
        break;
    }
    case StructTag: {
        if (!pwCarries(type))
            break;
        StructNode *st = (StructNode *)type;
        INode **nodesp;
        uint32_t cnt;
        int changing = r->ownblock && shapeChanging(st);
        for (nodelistFor(&st->fields, cnt, nodesp)) {
            INode *ftype = ((IExpNode *)*nodesp)->vtype;
            INode *fdcl = changing ? itypeGetTypeDcl(ftype) : NULL;
            // A collection's block: what its elements borrow, not a view of a slot
            pwReachTargets(r, fdcl && fdcl->tag == PtrTag ? ((StarNode *)fdcl)->vtexp : ftype, depth + 1);
        }
        if (st->derived) {
            for (nodesFor(st->derived, cnt, nodesp))
                pwReachTargets(r, *nodesp, depth + 1);
        }
        break;
    }
    default:
        break;
    }
}

// May a borrow of a value of 'type' be one of the result's?
static int pwReachMatch(PwReach *r, INode *type) {
    if (r->any) {
        // A global holds what a borrow of a trait points at only if it holds a value that could
        // be one. (What it holds behind a virtual reference of its own is taken anyway,
        // pwReachWalk)
        if (!r->byglobal || r->anything)
            return 1;
        for (int i = 0; i < r->ntraits; ++i) {
            if (pwMayBe(type, r->traits[i]))
                return 1;
        }
    }
    for (int i = 0; i < r->ntargets; ++i) {
        // A '&str' views bytes, as a '&Array[u8]' does: each is had from the other's storage.
        // Not where a yes lets a borrow leave ('offered'): there the trait names which it gives
        INode *want = r->targets[i] == (INode *)strTypeDcl && !r->offered ? (INode *)u8Type : r->targets[i];
        INode *have = type == (INode *)strTypeDcl && !r->offered ? (INode *)u8Type : type;
        if (itypeIsSame(want, have))
            return 1;
    }
    return 0;
}

// What a type's public methods hand out
//
// Safe code outside a type reaches what its private storage holds only through the type's public
// methods, and a call is judged by its signature. So a raw pointer a struct holds is followed,
// by the walk of what a parameter reaches and by what a trait's methods hand out (pwHands), only
// as far as those methods hand out what it points at: a public method that returns, or writes
// through a '&mut' parameter, a borrowed reference to the pointer's type or to something within
// it, a value holding one, or a view that carries a raw pointer of its own. 'List''s methods
// return '&T' and slices of 'T', never a '&MemRegion', so its 'region' is not followed; a
// struct's second block of Strings that a method lends is. Code in the type's own module reads
// the private fields, and is checked by its own body.

#define PwHandedMax 32
#define PwHandedSeen 24

typedef struct {
    INode *types[PwHandedMax];      // the types a borrow or view handed out may point at
    int n;
    int all;                        // a borrow of a trait, more than are kept, or a signature not read: anything
    INode *seen[PwHandedSeen];      // the structs entered, so that a type that holds itself ends
    int nseen;
} PwHanded;

static void pwHandedAdd(PwHanded *hd, INode *type) {
    if (type == NULL)
        return;
    // A '&str' views bytes, as a '&Array[u8]' does
    if (type == (INode *)strTypeDcl)
        type = (INode *)u8Type;
    for (int i = 0; i < hd->n; ++i) {
        if (itypeIsSame(hd->types[i], type))
            return;
    }
    if (hd->n == PwHandedMax)
        hd->all = 1;
    else
        hd->types[hd->n++] = type;
}

// Add what a value of 'type' hands out: where it is a borrowed reference, its referent; and
// a raw pointer's, when 'byval' (reached by value, not through a borrow: the pointer is the
// value's own, and not the borrowed referent's)
static void pwHandedType(PwHanded *hd, INode *type, int byval, int depth) {
    type = type ? itypeGetTypeDcl(type) : NULL;
    if (type == NULL || hd->all)
        return;
    if (depth > 12) {
        hd->all = 1;
        return;
    }
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag: {
        INode *to = itypeGetTypeDcl(((RefNode *)type)->vtexp);
        if (to == NULL)
            return;
        if (pwIsBorrowed(type)) {
            // A trait: whatever implements it
            if (type->tag == VirtRefTag || (to->tag == StructTag && (to->flags & TraitType) && !reshapeIsSum(to))) {
                hd->all = 1;
                return;
            }
            pwHandedAdd(hd, to);
            if (to->tag == ArrayTag)
                pwHandedAdd(hd, itypeGetTypeDcl(arrayElemType(to)));
            pwHandedType(hd, to, 0, depth + 1);
        }
        else
            pwHandedType(hd, to, byval, depth + 1);
        return;
    }
    case PtrTag: {
        if (!byval)
            return;
        INode *to = itypeGetTypeDcl(((StarNode *)type)->vtexp);
        pwHandedAdd(hd, to);
        pwHandedType(hd, to, 1, depth + 1);
        return;
    }
    case ArrayTag:
        pwHandedType(hd, arrayElemType(type), byval, depth + 1);
        return;
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp))
            pwHandedType(hd, *nodesp, byval, depth + 1);
        return;
    }
    case StructTag: {
        // (a value that carries no borrow holds nothing a result borrows from)
        if (!pwCarries(type))
            return;
        for (int i = 0; i < hd->nseen; ++i) {
            if (hd->seen[i] == type)
                return;
        }
        if (hd->nseen == PwHandedSeen) {
            hd->all = 1;
            return;
        }
        hd->seen[hd->nseen++] = type;
        StructNode *st = (StructNode *)type;
        INode **nodesp;
        uint32_t cnt;
        if (reshapeIsSum(type)) {
            if (st->derived) {
                for (nodesFor(st->derived, cnt, nodesp))
                    pwHandedType(hd, *nodesp, byval, depth + 1);
            }
            return;
        }
        for (nodelistFor(&st->fields, cnt, nodesp))
            pwHandedType(hd, ((IExpNode *)*nodesp)->vtype, byval, depth + 1);
        return;
    }
    default:
        return;
    }
}

// What a public method hands out: what it returns, or writes through a reference it is handed
static void pwHandedFn(PwHanded *hd, StructNode *st, FnDclNode *fn) {
    if (!(fn->flags & FlagPub) || structIsInheritedInlineDefault(st, fn))
        return;
    fnSigDemand(fn);
    FnSigNode *sig = fn->vtype ? (FnSigNode *)itypeGetTypeDcl(fn->vtype) : NULL;
    if (sig == NULL || sig->tag != FnSigTag) {
        hd->all = 1;
        return;
    }
    pwHandedType(hd, sig->rettype, 1, 0);
    for (uint32_t i = 0; i < sig->parms->used; ++i) {
        VarDclNode *parm = (VarDclNode *)nodesGet(sig->parms, i);
        if (i == 0 && parm->namesym == selfName)
            continue;
        INode *ptype = itypeGetTypeDcl(parm->vtype);
        if (ptype && (ptype->tag == RefTag || ptype->tag == ArrayRefTag) && pwIsBorrowed(ptype)
                && (permGetFlags(((RefNode *)ptype)->perm) & MayWrite))
            pwHandedType(hd, ((RefNode *)ptype)->vtexp, 1, 0);
    }
}

// Is 'find' the type 'type' is, or one it holds by value, in an owned reference, an array, a
// tuple, a variant or behind a raw pointer?
static int pwHeldWithin(INode *find, INode *type, INode **seen, int *nseen, int depth) {
    type = type ? itypeGetTypeDcl(type) : NULL;
    if (type == NULL)
        return 0;
    if (depth > 8)
        return 1;
    if (itypeIsSame(find, type))
        return 1;
    INode **nodesp;
    uint32_t cnt;
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        // (a borrow's referent is another value's)
        return !pwIsBorrowed(type) && pwHeldWithin(find, ((RefNode *)type)->vtexp, seen, nseen, depth + 1);
    case PtrTag:
        return pwHeldWithin(find, ((StarNode *)type)->vtexp, seen, nseen, depth + 1);
    case ArrayTag:
        return pwHeldWithin(find, arrayElemType(type), seen, nseen, depth + 1);
    case TTupleTag:
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (pwHeldWithin(find, *nodesp, seen, nseen, depth + 1))
                return 1;
        }
        return 0;
    case StructTag: {
        for (int i = 0; i < *nseen; ++i) {
            if (seen[i] == type)
                return 0;
        }
        if (*nseen == PwHandedSeen)
            return 1;
        seen[(*nseen)++] = type;
        StructNode *st = (StructNode *)type;
        if (reshapeIsSum(type)) {
            if (st->derived) {
                for (nodesFor(st->derived, cnt, nodesp)) {
                    if (pwHeldWithin(find, *nodesp, seen, nseen, depth + 1))
                        return 1;
                }
            }
            return 0;
        }
        for (nodelistFor(&st->fields, cnt, nodesp)) {
            if (pwHeldWithin(find, ((IExpNode *)*nodesp)->vtype, seen, nseen, depth + 1))
                return 1;
        }
        return 0;
    }
    default:
        return 0;
    }
}

typedef struct {
    StructNode *st;
    INode *pointee;
    uint8_t handed;
} PwPtrAt;

static PwPtrAt *pwPtrCache = NULL;
static uint32_t pwPtrCacheCap = 0;
static uint32_t pwPtrCacheUsed = 0;

// Do 'st''s public methods hand out what its raw pointer to 'pointee' points at?
static int pwPtrHanded(StructNode *st, INode *pointee) {
    pointee = pointee ? itypeGetTypeDcl(pointee) : NULL;
    if (pointee == NULL || st->memlazy)
        return 1;
    for (uint32_t i = 0; i < pwPtrCacheUsed; ++i) {
        if (pwPtrCache[i].st == st && pwPtrCache[i].pointee == pointee)
            return pwPtrCache[i].handed;
    }
    PwHanded hd;
    memset(&hd, 0, sizeof(hd));
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&st->nodelist, cnt, nodesp)) {
        if ((*nodesp)->tag == FnDclTag)
            pwHandedFn(&hd, st, (FnDclNode *)*nodesp);
        else if ((*nodesp)->tag == FnOverloadDclTag) {
            INode **op;
            uint32_t oc;
            for (nodesFor(((FnOverloadDclNode *)*nodesp)->overloads, oc, op)) {
                if ((*op)->tag == FnDclTag)
                    pwHandedFn(&hd, st, (FnDclNode *)*op);
            }
        }
    }
    int handed = hd.all;
    INode *seen[PwHandedSeen];
    for (int i = 0; i < hd.n && !handed; ++i) {
        int nseen = 0;
        handed = pwHeldWithin(hd.types[i], pointee, seen, &nseen, 0);
    }
    if (pwPtrCacheUsed >= pwPtrCacheCap)
        pwPtrCache = (PwPtrAt *)pathGrow(pwPtrCache, &pwPtrCacheCap, sizeof(PwPtrAt));
    pwPtrCache[pwPtrCacheUsed].st = st;
    pwPtrCache[pwPtrCacheUsed].pointee = pointee;
    pwPtrCache[pwPtrCacheUsed++].handed = (uint8_t)handed;
    return handed;
}

// What one asking of a trait's methods may walk. Each type is walked once for how it was
// reached, and types are many behind a trait whose methods are handed a library's values,
// so the bound is far past any program's: a lower one answers yes for an unrelated type
#define PwHandsVisits 100000

typedef struct {
    INode *type;
    uint8_t how;                    // 1, through a borrow; 2, as a trait object
} PwHandsAt;

// The types walked so far, the list kept for the next asking
static PwHandsAt *pwHandsList = NULL;
static uint32_t pwHandsCap = 0;

typedef struct {
    uint32_t ntypes;                // the types walked, in 'pwHandsList'
    int visits;
} PwHands;

static int pwTraitHands(PwReach *r, INode *trait, int lent, int fields, PwHands *h, int depth);

// Was this type walked so already? Else it is recorded
static int pwHandsSeen(PwHands *h, INode *type, int how) {
    for (uint32_t i = 0; i < h->ntypes; ++i) {
        if (pwHandsList[i].type == type && pwHandsList[i].how == how)
            return 1;
    }
    if (h->ntypes >= pwHandsCap)
        pwHandsList = (PwHandsAt *)pathGrow(pwHandsList, &pwHandsCap, sizeof(PwHandsAt));
    pwHandsList[h->ntypes].type = type;
    pwHandsList[h->ntypes++].how = (uint8_t)how;
    return 0;
}

// Can a borrow of one of the result's targets be had from a value of 'type' that a trait's
// method hands out? 'lent' says the value is reached through a borrow, so that it, and
// everything it holds, can be borrowed as long. Past the bounds it answers yes
static int pwHands(PwReach *r, INode *type, int lent, PwHands *h, int depth) {
    type = type ? itypeGetTypeDcl(type) : NULL;
    if (type == NULL)
        return 0;
    if (depth > 200 || ++h->visits > PwHandsVisits)
        return 1;
    if (lent && pwReachMatch(r, type))
        return 1;
    if (pwHandsSeen(h, type, lent))
        return 0;

    INode **nodesp;
    uint32_t cnt;
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag: {
        RefNode *ref = (RefNode *)type;
        // Nothing is read through 'opaq', and no borrow outlives a lock's guard
        if (itypeGetTypeDcl(ref->perm) == (INode *)opaqPerm || permIsLock(ref->perm))
            return pwIsBorrowed(type) && pwReachMatch(r, itypeGetTypeDcl(ref->vtexp));
        if (pwIsBorrowed(type)) {
            if (r->any)
                return 1;
            lent = 1;
        }
        if (type->tag == VirtRefTag)
            return pwTraitHands(r, ref->vtexp, lent, 1, h, depth + 1);
        return pwHands(r, ref->vtexp, lent, h, depth + 1);
    }
    case ArrayTag:
        return pwHands(r, arrayElemType(type), lent, h, depth + 1);
    case TTupleTag:
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (pwHands(r, *nodesp, lent, h, depth + 1))
                return 1;
        }
        return 0;
    case StructTag: {
        StructNode *st = (StructNode *)type;
        if (reshapeIsSum(type)) {
            if (st->derived) {
                for (nodesFor(st->derived, cnt, nodesp)) {
                    if (pwHands(r, *nodesp, lent, h, depth + 1))
                        return 1;
                }
            }
            return 0;
        }
        // (a trait here is a plain reference's referent: no method can be called through
        // one, so its fields are what it offers)
        for (nodelistFor(&st->fields, cnt, nodesp)) {
            INode *ftype = itypeGetTypeDcl(((IExpNode *)*nodesp)->vtype);
            if (ftype == NULL)
                continue;
            // A raw pointer: a collection's block, or the view a borrow-carrying struct holds
            if (ftype->tag == PtrTag) {
                if ((lent || pwCarries(type)) && pwPtrHanded(st, ((StarNode *)ftype)->vtexp)
                        && pwHands(r, ((StarNode *)ftype)->vtexp, 1, h, depth + 1))
                    return 1;
            }
            else if (pwHands(r, ftype, lent, h, depth + 1))
                return 1;
        }
        return 0;
    }
    default:
        return 0;
    }
}

// Can what is behind a trait object hand out one of the result's targets, as its trait's
// signature says: what a public method returns, or writes through a reference it is
// handed, and (where 'fields') what a public field holds?
static int pwTraitHands(PwReach *r, INode *trait, int lent, int fields, PwHands *h, int depth) {
    trait = itypeGetTypeDcl(trait);
    if (trait == NULL || trait->tag != StructTag)
        return 0;
    if (depth > 200 || ++h->visits > PwHandsVisits)
        return 1;
    if (fields && pwHandsSeen(h, trait, lent | 2))
        return 0;
    Vtable *vtable = ((StructNode *)trait)->vtable;
    if (vtable == NULL)
        return 1;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(vtable->methfld, cnt, nodesp)) {
        if ((*nodesp)->tag == FieldDclTag) {
            if (fields && pwHands(r, ((IExpNode *)*nodesp)->vtype, lent, h, depth + 1))
                return 1;
            continue;
        }
        FnSigNode *sig = (FnSigNode *)itypeGetTypeDcl(((FnDclNode *)*nodesp)->vtype);
        if (sig == NULL || sig->tag != FnSigTag)
            return 1;
        if (pwHands(r, sig->rettype, 0, h, depth + 1))
            return 1;
        // (the first parameter is the receiver)
        for (uint32_t i = 1; i < sig->parms->used; ++i) {
            INode *ptype = itypeGetTypeDcl(((IExpNode *)nodesGet(sig->parms, i))->vtype);
            if (ptype && (ptype->tag == RefTag || ptype->tag == ArrayRefTag) && pwIsBorrowed(ptype)
                    && (permGetFlags(((RefNode *)ptype)->perm) & MayWrite)
                    && pwHands(r, ((RefNode *)ptype)->vtexp, 0, h, depth + 1))
                return 1;
        }
    }
    return 0;
}

static void pwReachWalk(PwReach *r, INode *type, INode *cont, int shared, int owner, int depth);

// A trait object met on the way: its trait's public fields are walked as a struct's are,
// and its methods are asked whether they hand out what the result could point at
static void pwReachTrait(PwReach *r, RefNode *ref, INode *cont, int shared, int owner, int depth, int uniq) {
    INode *trait = itypeGetTypeDcl(ref->vtexp);
    if (trait == NULL || trait->tag != StructTag)
        return;
    int known = 0;
    for (int i = 0; i < r->nmet; ++i) {
        if (r->met[i] == trait) {
            known = 1;
            r->metuniq[i] &= uniq;
        }
    }
    if (!known && r->nmet < PwReachTraits) {
        r->metuniq[r->nmet] = uniq;
        r->met[r->nmet++] = trait;
    }
    Vtable *vtable = ((StructNode *)trait)->vtable;
    if (vtable) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(vtable->methfld, cnt, nodesp)) {
            if ((*nodesp)->tag == FieldDclTag)
                pwReachWalk(r, ((IExpNode *)*nodesp)->vtype, cont, shared, owner, depth + 1);
        }
    }
    // The first trait met that hands out a target as named is kept. One that does so only by
    // 'str' and 'u8' being matched stands until such a one is met
    if (r->handed == NULL || r->handedmatched) {
        PwHands h;
        h.ntypes = 0;
        h.visits = 0;
        int offered = r->offered;
        r->offered = 1;
        if (pwTraitHands(r, trait, 0, 0, &h, 0)) {
            r->handed = trait;
            r->handedmatched = 0;
        }
        r->offered = offered;
        if (r->handed == NULL && !offered) {
            h.ntypes = 0;
            h.visits = 0;
            if (pwTraitHands(r, trait, 0, 0, &h, 0)) {
                r->handed = trait;
                r->handedmatched = 1;
            }
        }
    }
}

static void pwReachFound(PwReach *r, INode *cont) {
    for (uint32_t i = 0; i < r->nconts; ++i) {
        if (pwReachConts[i] == cont)
            return;
    }
    if (r->nconts >= pwReachContCap)
        pwReachConts = (INode **)pathGrow(pwReachConts, &pwReachContCap, sizeof(INode *));
    pwReachConts[r->nconts++] = cont;
}

// Walk what a value of 'type' reaches. 'cont' is the container a borrow of it would be
// marked for, NULL where it would not be; 'shared', that others may write by the way to it;
// 'owner', that the way passed an owner others hold too
static void pwReachNotePar(PwReach *r, INode *cont, INode *parent) {
    PwPar *p = NULL;
    for (uint32_t i = 0; i < r->npar && !p; ++i) {
        if (pwReachPars[i].cont == cont)
            p = &pwReachPars[i];
    }
    // Reached by value from the first struct walked, by the structs held on the way
    int byvalue = !pwChainBroken && pwChainN > 0;
    if (p) {
        if (p->parent != parent)
            p->parent = pwParAmbig;
        if (!byvalue || p->root != pwChain[0])
            p->typeonly = 1;
    }
    else {
        if (r->npar >= pwReachParCap)
            pwReachPars = (PwPar *)pathGrow(pwReachPars, &pwReachParCap, sizeof(PwPar));
        p = &pwReachPars[r->npar++];
        p->cont = cont;
        p->parent = parent;
        p->root = byvalue ? pwChain[0] : NULL;
        p->nset = 0;
        p->typeonly = !byvalue;
    }
    for (int i = 1; byvalue && !p->typeonly && i < pwChainN; ++i) {
        int k = 0;
        while (k < p->nset && p->set[k] != pwChain[i])
            ++k;
        if (k == p->nset) {
            if (p->nset >= PwChainMax)
                p->typeonly = 1;
            else
                p->set[p->nset++] = pwChain[i];
        }
    }
}

// The struct 'type' met again, by a way that may be another chain
static void pwReachNoteDup(PwReach *r, INode *type) {
    int broken = pwChainBroken || pwChainN == 0;
    for (uint32_t i = 0; i < r->ndup; ++i) {
        PwDup *o = &pwReachDups[i];
        if (o->type == type && o->broken == broken && (broken || (o->n == pwChainN
                && memcmp(o->chain, pwChain, pwChainN * sizeof(INode *)) == 0)))
            return;
    }
    if (r->ndup >= PwDupMax) {
        r->dupover = 1;
        return;
    }
    PwDup *d = &pwReachDups[r->ndup++];
    d->type = type;
    d->broken = pwChainBroken || pwChainN == 0;
    d->root = d->broken ? NULL : pwChain[0];
    d->n = pwChainN;
    memcpy(d->chain, pwChain, pwChainN * sizeof(INode *));
}

// How a collection is reached, for a loan of a view into it from the lent struct 'lent': the
// interned set of it and each struct that holds it by value between (reshapeDirectIntern), or NULL
// where it is also reached some way that is not by value from 'lent' (asked by type)
static INode **pwReachDirectOf(PwReach *r, INode *cont, INode *lent) {
    PwPar *p = NULL;
    for (uint32_t i = 0; i < r->npar && !p; ++i) {
        if (pwReachPars[i].cont == cont)
            p = &pwReachPars[i];
    }
    if (p == NULL || p->typeonly || r->dupover || p->root == NULL || !(p->root == lent || itypeIsSame(p->root, lent)))
        return NULL;
    INode *set[PwChainMax + 1];
    int n = 0;
    set[n++] = cont;
    for (int i = 0; i < p->nset; ++i)
        set[n++] = p->set[i];
    // A struct on the way met again by another chain holds the collection by that chain too
    int grew = 1;
    while (grew) {
        grew = 0;
        for (uint32_t d = 0; d < r->ndup; ++d) {
            PwDup *dup = &pwReachDups[d];
            int on = 0;
            for (int i = 1; i < n && !on; ++i)
                on = set[i] == dup->type;
            if (!on)
                continue;
            if (dup->broken || dup->root != p->root)
                return NULL;
            for (int c = 1; c < dup->n; ++c) {
                int k = 0;
                while (k < n && set[k] != dup->chain[c])
                    ++k;
                if (k == n) {
                    if (n > PwChainMax)
                        return NULL;
                    set[n++] = dup->chain[c];
                    grew = 1;
                }
            }
        }
    }
    // The collection first, the rest in a fixed order
    for (int i = 1; i < n; ++i) {
        for (int j = i + 1; j < n; ++j) {
            if ((uintptr_t)set[j] < (uintptr_t)set[i]) {
                INode *t = set[i];
                set[i] = set[j];
                set[j] = t;
            }
        }
    }
    return reshapeDirectIntern(set, n);
}

// The struct that holds the collection 'cont' by value, where the walk found it held in one only
static INode *pwReachParentOf(PwReach *r, INode *cont) {
    for (uint32_t i = 0; i < r->npar; ++i) {
        if (pwReachPars[i].cont == cont)
            return pwReachPars[i].parent == pwParAmbig ? NULL : pwReachPars[i].parent;
    }
    return NULL;
}

static void pwReachWalkIn(PwReach *r, INode *type, INode *cont, int shared, int owner, int depth) {
    type = itypeGetTypeDcl(type);
    // (a bound on the stack only: no type is written this deep)
    if (type == NULL || depth > 64)
        return;
    // Noted before the walk is cut short for a type met before: each way in counts
    if (type->tag == StructTag && shapeChanging((StructNode *)type))
        pwReachNotePar(r, type, pwReachParent);
    if (cont && shared && owner && pwReachMatch(r, type))
        pwReachFound(r, cont);
    uint8_t how = (uint8_t)((shared ? 1 : 0) | (owner ? 2 : 0));
    for (uint32_t i = 0; i < r->nseen; ++i) {
        if (pwReachSeen[i].type == type && pwReachSeen[i].cont == cont && pwReachSeen[i].how == how) {
            if (type->tag == StructTag)
                pwReachNoteDup(r, type);
            return;
        }
    }
    if (r->nseen >= pwReachSeenCap)
        pwReachSeen = (PwReachAt *)pathGrow(pwReachSeen, &pwReachSeenCap, sizeof(PwReachAt));
    pwReachSeen[r->nseen].type = type;
    pwReachSeen[r->nseen].cont = cont;
    pwReachSeen[r->nseen++].how = how;

    switch (type->tag) {
    case StructTag: {
        StructNode *st = (StructNode *)type;
        INode **nodesp;
        uint32_t cnt;
        // An enum: what is in a variant goes when another is stored
        if (reshapeIsSum(type)) {
            pwReachParent = NULL;
            pwChainBroken = 1;
            if (st->derived) {
                for (nodesFor(st->derived, cnt, nodesp))
                    pwReachWalk(r, *nodesp, shared ? type : cont, shared, owner, depth + 1);
            }
            break;
        }
        // A trait here is a plain reference's referent: no method can be called through
        // one, so its fields, walked as a struct's are, are what it offers
        int changing = shapeChanging(st);
        // What a trait or a variant of an enum holds, other types hold too: no one parent
        INode *basetrait = st->basetrait;
        pwReachParent = (type->flags & TraitType) || (basetrait && reshapeIsSum(itypeGetTypeDcl(basetrait))) ? NULL : type;
        if (pwReachParent == NULL || pwChainN >= PwChainMax)
            pwChainBroken = 1;
        else if (!pwChainBroken)
            pwChain[pwChainN++] = type;
        for (nodelistFor(&st->fields, cnt, nodesp)) {
            INode *ftype = itypeGetTypeDcl(((IExpNode *)*nodesp)->vtype);
            if (ftype == NULL)
                continue;
            // A collection's block, reached by its own raw pointer
            if (ftype->tag == PtrTag) {
                if (changing && pwPtrHanded(st, ((StarNode *)ftype)->vtexp))
                    pwReachWalk(r, ((StarNode *)ftype)->vtexp, shared ? type : cont, shared, owner, depth + 1);
            }
            else
                pwReachWalk(r, ftype, cont, shared, owner, depth + 1);
        }
        break;
    }
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag: {
        RefNode *ref = (RefNode *)type;
        INode *perm = itypeGetTypeDcl(ref->perm);
        // What a reference holds is no struct's by value
        pwReachParent = NULL;
        pwChainBroken = 1;
        // Nothing is read through 'opaq', and a lock's value only through a guard that ends
        // in the callee, which no borrow it returns may outlive
        if (perm == (INode *)opaqPerm || permIsLock(ref->perm))
            break;
        if (pwIsBorrowed(type)) {
            if (r->owned)
                break;
            // A held borrow: its own loans say where it points, and a borrow through it is
            // marked for no owner, but past a shared owner others write by it too
            int past = pwMayAliasWritten(type) || (shared && perm == (INode *)uniPerm);
            if (type->tag != VirtRefTag)
                pwReachWalk(r, ref->vtexp, NULL, past, owner, depth + 1);
            else
                pwReachTrait(r, ref, NULL, past, owner, depth, 0);
            break;
        }
        // An owner: stored over, it frees what it holds
        int writers = pwMayAliasWritten(type);
        int inshared = shared || writers;
        int inowner = owner || writers;
        INode *incont = inshared && inowner ? reshapeOwnerCont(type) : cont;
        if (type->tag == VirtRefTag) {
            // A trait object: what it holds is unknown
            r->unseen = itypeGetTypeDcl(ref->vtexp);
            if (inshared && inowner)
                pwReachFound(r, incont);
            pwReachTrait(r, ref, incont, inshared, inowner, depth, !inshared);
        }
        else
            pwReachWalk(r, ref->vtexp, incont, inshared, inowner, depth + 1);
        break;
    }
    case ArrayTag:
        pwReachParent = NULL;
        pwChainBroken = 1;
        pwReachWalk(r, arrayElemType(type), cont, shared, owner, depth + 1);
        break;
    case TTupleTag: {
        INode **nodesp;
        uint32_t cnt;
        pwReachParent = NULL;
        pwChainBroken = 1;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp))
            pwReachWalk(r, *nodesp, cont, shared, owner, depth + 1);
        break;
    }
    default:
        break;
    }
}

static void pwReachWalk(PwReach *r, INode *type, INode *cont, int shared, int owner, int depth) {
    INode *outer = pwReachParent;
    int outerN = pwChainN;
    int outerBroken = pwChainBroken;
    pwReachWalkIn(r, type, cont, shared, owner, depth);
    pwReachParent = outer;
    pwChainN = outerN;
    pwChainBroken = outerBroken;
}

// A parameter passed by value: only the borrows it holds can be what the result points into,
// for what it owns is the callee's and ends there. Not what a shared owner it holds ('Rc[mut, ..]')
// owns, which other holders of the owner keep after the call: a borrow held inside it ('Rc[mut, &uni
// List]') is reached by those holders' names too, so what it points at is reached past a shared
// owner ('shared'; the callee can see no other holder, so only its caller can ask for them)
static void pwReachByValue(PwReach *r, INode *type, int depth, int shared) {
    type = itypeGetTypeDcl(type);
    if (type == NULL || depth > 6 || !pwCarries(type) || ++r->visits > PwReachVisits)
        return;
    INode **nodesp;
    uint32_t cnt;
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
        if (pwIsBorrowed(type))
            pwReachWalk(r, ((RefNode *)type)->vtexp, NULL, shared || pwMayAliasWritten(type), shared, 0);
        else if (shared || pwMayAliasWritten(type))
            pwReachByValue(r, ((RefNode *)type)->vtexp, depth + 1, 1);
        break;
    case VirtRefTag:
        if (pwIsBorrowed(type))
            pwReachTrait(r, (RefNode *)type, NULL, shared || pwMayAliasWritten(type), shared, 0, 0);
        break;
    case ArrayTag:
        pwReachByValue(r, arrayElemType(type), depth + 1, shared);
        break;
    case TTupleTag:
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp))
            pwReachByValue(r, *nodesp, depth + 1, shared);
        break;
    case StructTag: {
        StructNode *st = (StructNode *)type;
        for (nodelistFor(&st->fields, cnt, nodesp))
            pwReachByValue(r, ((IExpNode *)*nodesp)->vtype, depth + 1, shared);
        if (st->derived) {
            for (nodesFor(st->derived, cnt, nodesp))
                pwReachByValue(r, *nodesp, depth + 1, shared);
        }
        break;
    }
    default:
        break;
    }
}

// A number for each container ever marked so, which with the argument keys its loan: a
// walk of a loop again, or one that finds other containers, meets the same loan for the same
static uint32_t pwReachContKey(INode *cont) {
    static INode **conts = NULL;
    static uint32_t used = 0;
    static uint32_t cap = 0;
    for (uint32_t i = 0; i < used; ++i) {
        if (conts[i] == cont)
            return i;
    }
    if (used >= cap)
        conts = (INode **)pathGrow(conts, &cap, sizeof(INode *));
    conts[used] = cont;
    return used++;
}

// Does storing over 'lval' free something that holds what a result from behind a trait
// object may point at? The value replaced whole takes what it holds and owns with it
static int pwUnseenStoreHits(INode *lval, PwUnseen *unseen) {
    INode *stored = iexpGetTypeDcl(lval);
    if (stored == NULL)
        return 0;
    // A local owning reference is its own place: the others' hold keeps what it points at
    if ((stored->tag == RefTag || stored->tag == VirtRefTag) && !pwIsBorrowed(stored)
            && reshapeUniqueLocalOf(lval, reshapeOwnerCont(stored)))
        return 0;
    PwReach r;
    memset(&r, 0, sizeof(r));
    memcpy(r.targets, unseen->targets, sizeof(r.targets));
    r.ntargets = unseen->ntargets;
    r.any = unseen->any;
    r.anything = unseen->anything;
    r.owned = 1;
    pwReachWalk(&r, stored, NULL, 1, 1, 0);
    return r.nconts > 0 || r.unseen != NULL;
}

// The collections, enums and owners holding what 'unseen' names that a call could reach:
// through what it is handed, or through a global. Copied out of the walk's list, which
// asking of each may walk again
static uint32_t pwUnseenConts(FnCallNode *call, PwUnseen *unseen, INode ***conts) {
    PwReach r;
    memset(&r, 0, sizeof(r));
    memcpy(r.targets, unseen->targets, sizeof(r.targets));
    r.ntargets = unseen->ntargets;
    r.any = unseen->any;
    r.anything = unseen->anything;
    memcpy(r.traits, unseen->traits, sizeof(r.traits));
    r.ntraits = unseen->ntraits;
    FnSigNode *sig = (FnSigNode *)iexpGetDerefTypeDcl(call->objfn);
    uint32_t nargs = call->args ? call->args->used : 0;
    for (uint32_t i = 0; i < nargs; ++i) {
        INode *type = sig && sig->tag == FnSigTag && i < sig->parms->used
            ? iexpGetTypeDcl(nodesGet(sig->parms, i)) : iexpGetTypeDcl(nodesGet(call->args, i));
        pwReachWalk(&r, type, NULL, 1, 1, 0);
    }
    // A global is a holder of what the borrow points at only if its type could hold one
    r.byglobal = 1;
    for (uint32_t i = 0; i < reshapeGlobalCount(); ++i)
        pwReachWalk(&r, reshapeGlobalAt(i)->vtype, NULL, 1, 1, 0);
    *conts = (INode **)memAllocBlk((r.nconts ? r.nconts : 1) * sizeof(INode *));
    memcpy(*conts, pwReachConts, r.nconts * sizeof(INode *));
    return r.nconts;
}

// The same, of what a dying value of 'type' reaches
static uint32_t pwUnseenTypeConts(INode *type, PwUnseen *unseen, INode ***conts) {
    PwReach r;
    memset(&r, 0, sizeof(r));
    memcpy(r.targets, unseen->targets, sizeof(r.targets));
    r.ntargets = unseen->ntargets;
    r.any = unseen->any;
    r.anything = unseen->anything;
    memcpy(r.traits, unseen->traits, sizeof(r.traits));
    r.ntraits = unseen->ntraits;
    pwReachWalk(&r, type, NULL, 1, 1, 0);
    r.byglobal = 1;
    for (uint32_t i = 0; i < reshapeGlobalCount(); ++i)
        pwReachWalk(&r, reshapeGlobalAt(i)->vtype, NULL, 1, 1, 0);
    *conts = (INode **)memAllocBlk((r.nconts ? r.nconts : 1) * sizeof(INode *));
    memcpy(*conts, pwReachConts, r.nconts * sizeof(INode *));
    return r.nconts;
}

// Could a value of 'type' hold, own or point at a value of one of the traits in 'r'? What
// is behind a virtual reference is not known, so it could be one; as could anything past
// the bound. Raw pointers are followed, and every reference whatever its permission
static int pwMayHoldOfTrait(PwReach *r, INode *type, INode **seen, int *nseen) {
    type = type ? itypeGetTypeDcl(type) : NULL;
    if (type == NULL || type == unknownType)
        return 1;
    INode **nodesp;
    uint32_t cnt;
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
        // An owning reference ('Rc', 'Uni', 'Arc', a lock's): a view into what it owns is not made
        // from a global's name, since a caller refuses a borrow taken from one (1100)
        if (!pwIsBorrowed(type))
            return 0;
        return pwMayHoldOfTrait(r, ((RefNode *)type)->vtexp, seen, nseen);
    case VirtRefTag:
        return pwIsBorrowed(type) ? 1 : 0;
    case PtrTag:
        return pwMayHoldOfTrait(r, ((StarNode *)type)->vtexp, seen, nseen);
    case ArrayTag:
        return pwMayHoldOfTrait(r, arrayElemType(type), seen, nseen);
    case TTupleTag:
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (pwMayHoldOfTrait(r, *nodesp, seen, nseen))
                return 1;
        }
        return 0;
    case StructTag: {
        for (int i = 0; i < r->ntraits; ++i) {
            if (pwMayBe(type, r->traits[i]))
                return 1;
        }
        for (int i = 0; i < *nseen; ++i) {
            if (seen[i] == type)
                return 0;
        }
        if (*nseen >= PwHoldSeen)
            return 1;
        seen[(*nseen)++] = type;
        StructNode *st = (StructNode *)type;
        for (nodelistFor(&st->fields, cnt, nodesp)) {
            if (pwMayHoldOfTrait(r, ((IExpNode *)*nodesp)->vtype, seen, nseen))
                return 1;
        }
        if (st->derived) {
            for (nodesFor(st->derived, cnt, nodesp)) {
                if (pwMayHoldOfTrait(r, *nodesp, seen, nseen))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

// The borrows in 'r' point at values of traits and nothing else, and no global could hold
// such a value: no global is another way to what is borrowed, whatever collections it
// reaches ('&<Error' from a 'source', beside a global of Strings)
static int pwNoGlobalHolds(PwReach *r) {
    if (!r->any || r->anything || r->ntargets > 0 || r->ntraits == 0)
        return 0;
    INode *seen[PwHoldSeen];
    int nseen = 0;
    for (uint32_t i = 0; i < reshapeGlobalCount(); ++i) {
        if (pwMayHoldOfTrait(r, reshapeGlobalAt(i)->vtype, seen, &nseen))
            return 0;
    }
    return 1;
}

// The container is a struct that could hold no value of the traits in 'r' (a String's List, beside
// a borrow that is a trait's and nothing else): the borrow cannot point into it, so a global that
// reaches the container is no way to what is borrowed. Same preconditions as pwNoGlobalHolds
static int pwContHoldsNoTarget(PwReach *r, INode *cont) {
    if (!r->any || r->anything || r->ntargets > 0 || r->ntraits == 0)
        return 0;
    INode *c = cont ? itypeGetTypeDcl(cont) : NULL;
    if (c == NULL || c->tag != StructTag || (c->flags & TraitType) || reshapeIsSum(c))
        return 0;
    INode *seen[PwHoldSeen];
    int nseen = 0;
    return !pwMayHoldOfTrait(r, c, seen, &nseen);
}

// A loan for what a call's result may borrow from the argument at 'argi', marked for 'cont'.
// 'store' is 0 for the result, else one past the argument stored into: each has loans of its
// own, since what each hands out may point at differs (PwUnseen). 'own' says the container is
// what 'base' lends owns, not one past a shared owner (pwReachOwned). 'noholder' says no
// global could hold what the borrow points at (pwNoGlobalHolds)
static uint32_t pwReachLoan(FnCallNode *call, uint32_t argi, INode *cont, uint32_t base, uint32_t store,
        int own, int noholder, PwReach *r, PathSet **result) {
    INode *site = (INode *)nodesGet(call->args, argi);
    uint32_t key = pwReachContKey(cont) | ((store < 63 ? store : 63) << 22);
    uint32_t id = own ? loanMakeOwned(site, key, base) : loanMakeReach(site, key, base);
    if (id == 0)
        return 0;
    if (isNameUseNode(call->objfn) && ((NameUseNode *)call->objfn)->dclnode
            && ((NameUseNode *)call->objfn)->dclnode->tag == FnDclTag)
        loanReturnedBy(id, ((NameUseNode *)call->objfn)->namesym);
    loanShapeMark(id, cont);
    loanNoGlobalHolds(id, noholder || pwContHoldsNoTarget(r, cont));
    *result = pathSetAdd(*result, id);
    if (store == 0 && pwOwnCnt < sizeof(pwOwnLoans) / sizeof(pwOwnLoans[0]))
        pwOwnLoans[pwOwnCnt++] = id;
    return id;
}

// Walk what a parameter of type 'ptype' reaches, for the targets in 'r'. Returns the
// referent of a borrowed reference parameter, else NULL
static INode *pwReachParm(PwReach *r, INode *ptype, int seed) {
    if ((ptype->tag == RefTag || ptype->tag == ArrayRefTag) && pwIsBorrowed(ptype)) {
        INode *referent = itypeGetTypeDcl(((RefNode *)ptype)->vtexp);
        pwReachWalk(r, referent, NULL, seed, seed, 0);
        return referent;
    }
    if (ptype->tag == VirtRefTag && pwIsBorrowed(ptype))
        pwReachTrait(r, (RefNode *)ptype, NULL, seed, seed, 0, 0);
    else
        pwReachByValue(r, ptype, 0, 0);
    return NULL;
}

// Does a value of 'type' show a 'target' in what its type names, not looking inside a
// trait object?
static int pwShows(INode *type, INode *target, int depth) {
    type = type ? itypeGetTypeDcl(type) : NULL;
    if (type == NULL || depth > 8)
        return 0;
    if (itypeIsSame(type, target))
        return 1;
    INode **nodesp;
    uint32_t cnt;
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
        return pwShows(((RefNode *)type)->vtexp, target, depth + 1);
    case PtrTag:
        return pwShows(((StarNode *)type)->vtexp, target, depth + 1);
    case ArrayTag:
        return pwShows(arrayElemType(type), target, depth + 1);
    case TTupleTag:
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (pwShows(*nodesp, target, depth + 1))
                return 1;
        }
        return 0;
    case StructTag: {
        StructNode *st = (StructNode *)type;
        for (nodelistFor(&st->fields, cnt, nodesp)) {
            if (pwShows(((IExpNode *)*nodesp)->vtype, target, depth + 1))
                return 1;
        }
        if (st->derived) {
            for (nodesFor(st->derived, cnt, nodesp)) {
                if (pwShows(*nodesp, target, depth + 1))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

// Could a value behind the trait object be 'target'? A downcast gives a borrow of the
// concrete type, so a parameter that holds both a place of 'target' and the trait object may
// fill the place from the object (row 1039): the type shown at the place says nothing of what
// the caller put there. Asked of the types that may be the trait (pwMayBe)
static int pwTraitMayHide(INode *trait, INode *target) {
    return pwMayBe(target, trait);
}

// Does a parameter of the function being walked show 'target'? A function's callers hold the
// owners of what they lend it by the types it shows (row 1186): a downcast's value of a shown
// type is among them, whichever type the trait object is. A type only a local shows (a 'Both'
// this function built from 'None') says nothing to those callers
static int pwSigShows(INode *target) {
    if (pwCurFn == NULL)
        return 0;
    FnSigNode *sig = (FnSigNode *)itypeGetTypeDcl(pwCurFn->vtype);
    if (sig == NULL || sig->tag != FnSigTag)
        return 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(sig->parms, cnt, nodesp)) {
        if (pwShows(((IExpNode *)*nodesp)->vtype, target, 0))
            return 1;
    }
    return 0;
}

// Is each thing in 'targets' something the trait's methods or fields can give, or that the
// type of the parameter shows without the trait object being a way to it (pwTraitMayHide), where
// the signature of the function being walked shows it too (pwSigShows)? A trait object only
// met as one the argument alone owns ('uniq') needs no such signature: what a downcast of it
// gives lies in storage the argument's own loan covers (row 1186)
static int pwTraitGivesAll(PwReach *targets, INode *ptype, INode *trait, int uniq) {
    for (int i = 0; i < targets->ntargets; ++i) {
        if (pwShows(ptype, targets->targets[i], 0) && !pwTraitMayHide(trait, targets->targets[i])
                && (uniq || pwSigShows(targets->targets[i])))
            continue;
        PwReach one;
        memset(&one, 0, sizeof(one));
        one.targets[0] = targets->targets[i];
        one.ntargets = 1;
        one.offered = 1;
        PwHands h;
        h.ntypes = 0;
        h.visits = 0;
        if (!pwTraitHands(&one, trait, 0, 1, &h, 0))
            return 0;
    }
    return 1;
}

// Could the trait's signature give a borrow of 'valtype' out of 'cont' (a borrow into a
// container that changes shape, else NULL)? ('str' and 'u8' apart: PwReach 'offered')
// Its methods by what they hand out; its fields
// only where the walk of them finds that container behind a shared owner
static int pwTraitCouldGive(INode *trait, INode *valtype, INode *cont) {
    PwReach r;
    memset(&r, 0, sizeof(r));
    r.offered = 1;
    pwReachTargets(&r, valtype, 0);
    if (!r.any && r.ntargets == 0)
        return 0;
    PwHands h;
    h.ntypes = 0;
    h.visits = 0;
    if (pwTraitHands(&r, trait, 0, 0, &h, 0))
        return 1;
    Vtable *vtable = ((StructNode *)trait)->vtable;
    if (vtable == NULL || cont == NULL)
        return 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(vtable->methfld, cnt, nodesp)) {
        if ((*nodesp)->tag == FieldDclTag)
            pwReachWalk(&r, ((IExpNode *)*nodesp)->vtype, NULL, 0, 0, 1);
    }
    for (uint32_t k = 0; k < r.nconts; ++k) {
        if (pwReachConts[k] == cont)
            return 1;
    }
    return 0;
}

// A value carrying 'set', of type 'valtype', leaves the function at 'node' ('how', a
// LoanEscape): refused where it carries a borrow that passed a shared owner from a narrowed
// trait object, unless the trait could have given it
static void pwHiddenLeaves(INode *node, PathSet *set, INode *valtype, int how) {
    for (uint32_t i = 0; pathLoans && set && i < set->cnt; ++i) {
        uint32_t loan = loanOf(set->ids[i]);
        INode *trait = loanHidden(loan);
        if (trait && !pwTraitCouldGive(trait, valtype, loanShapeContainer(loan))) {
            loanHiddenLeaves(node, loan, how);
            return;
        }
    }
}

// A call that may store a 'stored' where it outlives the function, handed a downcast's value
// of type 'argtype': refused where that type has a shared owner of its own the callee could
// pass to what it stores ('put(c, out)')
static void pwHiddenStored(INode *node, PathSet *carried, INode *argtype, INode *stored, int how) {
    uint32_t loan = pathLoans ? loanNarrowedLoan(carried) : 0;
    if (!loan)
        return;
    PwReach r;
    memset(&r, 0, sizeof(r));
    pwReachTargets(&r, stored, 0);
    if (!r.any && r.ntargets == 0)
        return;
    pwReachParm(&r, argtype, 0);
    if (r.nconts == 0 && r.handed == NULL)
        return;
    INode *trait = loanNarrowedIn(carried);
    if (r.nconts == 0) {
        if (!pwTraitCouldGive(trait, stored, NULL))
            loanHiddenLeaves(node, loan, how);
        return;
    }
    // Every container is asked (row 1019): the trait could give one and not another. The list is
    // copied first, as pwReachShared does, because pwTraitCouldGive walks into the same list
    INode **done = (INode **)memAllocBlk((r.nconts + 1) * sizeof(INode *));
    memcpy(done, pwReachConts, r.nconts * sizeof(INode *));
    for (uint32_t k = 0; k < r.nconts; ++k) {
        if (!pwTraitCouldGive(trait, stored, done[k])) {
            loanHiddenLeaves(node, loan, how);
            return;
        }
    }
}

// What a trait object's methods may hand out: the loan marked for it is asked of every
// container a store or call could free that holds one of the targets (PwUnseen)
static void pwReachUnseen(uint32_t loan, PwReach *r) {
    if (loanUnseen(loan) != NULL)
        return;
    PwUnseen *unseen = (PwUnseen *)memAllocBlk(sizeof(PwUnseen));
    memcpy(unseen->targets, r->targets, sizeof(unseen->targets));
    unseen->ntargets = r->ntargets;
    unseen->any = r->any;
    memcpy(unseen->traits, r->traits, sizeof(unseen->traits));
    unseen->ntraits = r->ntraits;
    unseen->anything = r->anything;
    loanUnseenSet(loan, unseen);
}

// May the entry's loan let what its place holds be stored over: its own place's writers
// are left by it (loanLeavesWriters), it is read-only beside a 'mut' borrow that writes
// (loanBesideWriter), or it is the argument's own loan of a place others write by
// (loanSharedWriters)
static int pwLeavesOwners(uint32_t entry) {
    return loanLeavesWriters(loanOf(entry)) || loanBesideWriter(loanOf(entry))
        || (!(entry & LoanFar) && loanSharedWriters(loanOf(entry)));
}

// Is every 'cont' a value of the struct 'lent' leads to one of its own fields, held by value:
// no other field reaches one by any way, and a 'cont' reaches no other? Then a borrow into
// one, handed out of what lends 'lent', is into a field of that struct, as one taken through
// the field is ('x.label.view()', loanShapeOwnerSet): a call reshapes it only by reaching a
// 'lent', or by a reference or pointer that points at a 'cont' (reshapeCall, 'owner'). The
// same type held by any other struct is another value. Not asked of a trait, nor of a type
// with a base, whose fields a reference to the trait or base reaches
static int pwFieldsAloneHold(INode *lent, INode *cont) {
    if (lent == NULL || lent->tag != StructTag || (lent->flags & TraitType) || ((StructNode *)lent)->basetrait
            || cont->tag != StructTag || (cont->flags & TraitType))
        return 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&((StructNode *)cont)->fields, cnt, nodesp)) {
        if (reshapeReach(((IExpNode *)*nodesp)->vtype, cont, 0))
            return 0;
    }
    int held = 0;
    for (nodelistFor(&((StructNode *)lent)->fields, cnt, nodesp)) {
        INode *ftype = itypeGetTypeDcl(((IExpNode *)*nodesp)->vtype);
        if (ftype == cont)
            held = 1;
        else if (reshapeReach(ftype, cont, 0))
            return 0;
    }
    return held;
}

// What a call hands out may point into storage that what an argument lends owns: a list's
// block in a field of the struct lent, an owner's value, an enum's payload. The argument's
// loan keeps that place alive, but where it leaves writers (a 'mut' borrow of a local, or a
// read-only one beside a 'mut' borrow of it) it
// lets a store over the field, which frees the storage. So each such container is given a
// loan of the lent place, marked for the shape check. What an owner points at is freed by a
// store over the owner however deep it is held, so an owner is given one through a shared
// path that writes too ('pick(a)', 'a &mut Uni[T]'), as a borrow written in place is
// (pwOwnerLent), and where the lending follows the type lent, which follows no owner.
// 'first' holds the walk that found what is past a shared owner, its containers in 'done'
static PathSet *pwReachOwned(FnCallNode *call, uint32_t argi, INode *ptype, INode *wanted, PathSet *carried,
        int covered, uint32_t store, PwReach *first, INode **done, PathSet *result) {
    uint32_t i = 0;
    while (i < carried->cnt && !pwLeavesOwners(carried->ids[i]))
        ++i;
    // A place stored into that holds no borrow is handed no view of what the argument owns
    if (i == carried->cnt || !itypeCarriesEndingBorrow(wanted))
        return result;
    // A reference to a type that changes shape is followed by its lending (pwShapeLent): a
    // method's receiver, or a free function's argument (pwLentArg), for what is returned
    // ('covered') and for what is stored ('store')
    INode *lent = ptype->tag == RefTag ? itypeGetTypeDcl(((RefNode *)ptype)->vtexp) : NULL;
    INode *lentparm;
    int followed = lent && lent->tag == StructTag && shapeChanging((StructNode *)lent)
        && (covered || (store && ((argi == 0 && pwMethod(call)) || pwLentArg(call, argi, &lentparm))));
    // A type declaring 'NoLoanMut' (an arena) never moves what it lends
    int fixed = lent && lent->tag == StructTag && ((StructNode *)lent)->lends == LendsNoLoanMut;
    PwReach r;
    memset(&r, 0, sizeof(r));
    // (a reference handed over to be stored must not read as a view of a slot of a list
    // its own referent holds: 'nodes.push(c)', 'c' a '&mut Node' with a list of them)
    r.ownblock = 1;
    pwReachTargets(&r, wanted, 0);
    int noholder = pwNoGlobalHolds(&r);
    INode *referent = pwReachParm(&r, ptype, 1);
    uint32_t nfound = 0;
    INode **found = (INode **)memAllocBlk((r.nconts + 1) * sizeof(INode *));
    // Which of them the walk past a shared owner has given a loan already
    uint8_t *given = (uint8_t *)memAllocBlk(r.nconts + 1);
    // Where the lending follows the referent, for each container: the struct that holds it by value, and
    // the set of it and the structs between (pwReachDirectOf)
    INode **parent = (INode **)memAllocBlk((r.nconts + 1) * sizeof(INode *));
    INode ***dsets = (INode ***)memAllocBlk((r.nconts + 1) * sizeof(INode **));
    for (uint32_t k = 0; k < r.nconts; ++k) {
        INode *cont = pwReachConts[k];
        if (covered && cont == referent)
            continue;
        parent[nfound] = followed ? pwReachParentOf(&r, cont) : NULL;
        dsets[nfound] = followed ? pwReachDirectOf(&r, cont, lent) : NULL;
        uint32_t d = 0;
        while (d < first->nconts && done[d] != cont)
            ++d;
        given[nfound] = d < first->nconts;
        found[nfound++] = cont;
    }
    int handed = r.handed != NULL && r.handed != first->handed;
    for (; i < carried->cnt; ++i) {
        uint32_t base = loanOf(carried->ids[i]);
        if (!pwLeavesOwners(carried->ids[i]))
            continue;
        // Everything but an owner is only where the argument's own place is left writable. Where
        // the lending follows the referent (a method's receiver), the referent itself is skipped
        // below, but the collections it holds still get a loan (row 1042): a '&mut' of one of
        // them, which the lending of the referent's own type is never asked of, may be that very
        // collection ('l' of 'two_push(v: &Voice, l: &mut List[f32])', 'l' being 'v.pack')
        int others = (loanLeavesWriters(base) || loanBesideWriter(base));
        // An owner given one is given another of this loan where the place is shared: that
        // one is of the argument's first loan, a caller's where the argument is a parameter,
        // which a store by the parameter's own name is not asked of
        int shared = !fixed && !(carried->ids[i] & LoanFar) && loanSharedWriters(base);
        // A view into a struct lent by '&', which a call reaching a loan of a shared path may
        // hand out, has the struct as its owner where its own fields alone hold the container
        // (pwFieldsAloneHold), as a view taken through the field has (row 1041)
        INode *root = ptype->tag == RefTag && pwIsBorrowed(ptype) && !loanUniqAlias(base) ? lent : NULL;
        for (uint32_t k = 0; k < nfound; ++k) {
            int owner = !fixed && reshapeIsOwner(found[k]);
            // The walk counts every owner of a trait object, whose contents are unknown. One
            // held deeper than the argument's referent is counted for this only where the
            // result is a trait object's, or the trait's methods or fields could give it
            if (owner && !(others && !followed) && found[k]->tag == VirtRefTag && !r.any && found[k] != referent) {
                INode *trait = itypeGetTypeDcl(((RefNode *)found[k])->vtexp);
                owner = pwTraitCouldGive(trait, wanted, NULL);
            }
            if (followed && found[k] == referent && !owner)
                continue;
            // (where the lending follows the referent, the collections it holds, not a trait object's
            // unknown contents, which only an owner is asked of)
            if (given[k] ? owner && shared : (others && (!followed || found[k]->tag == StructTag)) || owner) {
                uint32_t id = pwReachLoan(call, argi, found[k], base, store, 1, noholder, &r, &result);
                // A collection inside the referent is reshaped by a call that reaches the struct
                // holding it, or a reference pointing at it, not by any struct that holds its own
                // of that type (row 1042)
                if (id && followed && !owner) {
                    // Reaching the referent is asked of the loan of the referent (the receiver's, with
                    // its exemptions); here, only a reference or pointer at the collection, or at a
                    // struct holding it by value between it and the referent, reaches this one. A
                    // collection also reached some other way keeps the ask by type
                    INode **dset = dsets[k];
                    if (dset) {
                        loanShapeDirectSet(id, dset);
                        if (parent[k])
                            loanShapeOwnerSet(id, parent[k], 1);
                    }
                }
                if (id && loanShapeOwner(id) == NULL && pwFieldsAloneHold(root, found[k]))
                    loanShapeOwnerSet(id, root, 1);
            }
        }
        if (handed && others && !followed) {
            uint32_t id = pwReachLoan(call, argi, r.handed, base, store, 1, noholder, &r, &result);
            if (id)
                pwReachUnseen(id, &r);
        }
    }
    return result;
}

// A closure's '()' is a method whose receiver holds what the closure borrows, and its body
// may hand out a borrow into what one of those borrows points at, as a function handed that
// reference may (pwLentArg). The borrow was made where the closure was, so nothing marked it:
// for each held borrow, each container its referent owns that holds what 'wanted' borrows is
// given a loan of the held borrow's place, marked for the shape check, as a container an
// argument owns is (pwReachOwned)
static PathSet *pwReachCaptured(FnCallNode *call, INode *wanted, PathSet *carried, uint32_t store,
        PathSet *result) {
    for (uint32_t i = 0; i < carried->cnt; ++i) {
        // The near loan is of the closure itself
        if (!(carried->ids[i] & LoanFar))
            continue;
        uint32_t base = loanOf(carried->ids[i]);
        INode *held = loanSiteType(base);
        if (held == NULL || held->tag != RefTag || !pwIsBorrowed(held))
            continue;
        // A borrow of a borrow holds loans of its own, followed here themselves
        INode *referent = itypeGetTypeDcl(((RefNode *)held)->vtexp);
        if (referent == NULL || pwIsBorrowed(referent))
            continue;
        PwReach r;
        memset(&r, 0, sizeof(r));
        pwReachTargets(&r, wanted, 0);
        int noholder = pwNoGlobalHolds(&r);
        r.owned = 1;
        pwReachParm(&r, held, 1);
        // A reference a caller lent, captured by value, has no place here: followed as storage
        // the function does not own, which any name may change
        int own = !loanFromCaller(base);
        for (uint32_t k = 0; k < r.nconts; ++k) {
            uint32_t id = pwReachLoan(call, 0, pwReachConts[k], base, store, own, noholder, &r, &result);
            if (id && !own)
                loanReachAsAlias(id);
        }
    }
    return result;
}

// Mark what a call's result may borrow through a shared owner from the argument at 'argi',
// which carries 'carried' into it. 'covered' says the lending of this argument already marks
// the referent's own type where it should (a receiver, a reference lent as pwLentArg does).
// A store through an argument hands out as the result does (pwStoreReach): 'wanted' is the
// type handed out, the result's or what the place stored into holds, and 'store' says which
// (pwReachLoan). Returns the loans made, added to 'result'. 'narrows', where given, is set to
// the trait where what the argument gives is held as a downcast's value is
static PathSet *pwReachShared(FnCallNode *call, uint32_t argi, INode *parmtype, INode *wanted, PathSet *carried,
        int covered, uint32_t store, PathSet *result, INode **narrows) {
    INode *ptype = itypeGetTypeDcl(parmtype);
    if (carried == NULL || ptype == NULL)
        return result;
    // The argument's own loan: a near one, which is what the argument points at
    uint32_t base = 0;
    int seed = 0;
    for (uint32_t i = 0; i < carried->cnt; ++i) {
        if (carried->ids[i] & LoanFar)
            continue;
        uint32_t id = loanOf(carried->ids[i]);
        if (base == 0)
            base = id;
        if (loanThroughSharedOwner(id))
            seed = 1;
    }
    if (base == 0)
        base = loanOf(carried->ids[0]);
    PwReach r;
    memset(&r, 0, sizeof(r));
    pwReachTargets(&r, wanted, 0);
    // A type naming no borrowed type hands back no view of anything
    if (!r.any && r.ntargets == 0)
        return result;
    // An argument a downcast gave: does the callee have a shared owner of its own to pass
    // from it ('helper(c)', 'c' a narrowed '&Holder')? Asked as if no owner had been
    // passed on the way to it, which the loans it carries say themselves
    INode *narrowed = loanNarrowedIn(carried);
    int pastowner = 0;
    if (narrowed) {
        PwReach own;
        memcpy(&own, &r, sizeof(own));
        pwReachParm(&own, ptype, 0);
        pastowner = own.nconts > 0 || own.handed != NULL;
    }
    PathSet *before = result;
    int noholder = pwNoGlobalHolds(&r);
    INode *referent = pwReachParm(&r, ptype, seed);
    // (kept: the walk of what the argument owns, below, uses the list again)
    INode **done = (INode **)memAllocBlk((r.nconts + 1) * sizeof(INode *));
    memcpy(done, pwReachConts, r.nconts * sizeof(INode *));
    for (uint32_t k = 0; k < r.nconts; ++k) {
        INode *cont = done[k];
        if (covered && cont == referent)
            continue;
        uint32_t id = pwReachLoan(call, argi, cont, base, store, 0, noholder, &r, &result);
        if (id == 0)
            break;
        if (pastowner)
            loanHiddenSet(id, narrowed);
    }
    // A trait object, what is behind which is not known: a virtual call's receiver, whose
    // signature's 'self' names the trait, or one the argument is or holds whose methods hand
    // out what the result could point at
    INode *self = argi == 0 && (call->flags & FlagVDisp) ? iexpGetTypeDcl(nodesGet(call->args, 0)) : NULL;
    INode *behind = self && self->tag == VirtRefTag ? itypeGetTypeDcl(((RefNode *)self)->vtexp) : r.handed;
    if (behind) {
        uint32_t id = pwReachLoan(call, argi, behind, base, store, 0, noholder, &r, &result);
        if (id)
            pwReachUnseen(id, &r);
        if (id && pastowner)
            loanHiddenSet(id, narrowed);
    }
    if (!seed)
        result = pwReachOwned(call, argi, ptype, wanted, carried, covered, store, &r, done, result);
    // A trait object whose signature can't give what the result may point at, where the
    // parameter's type shows no such thing either: the callee narrowed it, so what this
    // argument gave is held as a downcast's value is
    for (int i = 0; i < r.nmet; ++i) {
        if (pwTraitGivesAll(&r, ptype, r.met[i], r.metuniq[i]))
            continue;
        if (narrows)
            *narrows = r.met[i];
        result = pwNarrowSet(result, carried, r.met[i]);
        // (and the loans made for this argument beside them)
        for (uint32_t k = 0; result && k < result->cnt; ++k) {
            if (!pathSetHasLoan(before, loanOf(result->ids[k])) && !pathSetHasLoan(carried, loanOf(result->ids[k])))
                loanNarrow(loanOf(result->ids[k]), r.met[i]);
        }
        break;
    }
    FnDclNode *meth = argi == 0 ? pwMethod(call) : NULL;
    if (meth && meth->closure)
        result = pwReachCaptured(call, wanted, carried, store, result);
    return result;
}

// May the call store through another of its arguments a borrow into the storage
// the reference at 'i' points at? Asked by the types: another argument is a way
// to store a borrow that can end (pwStoreDepth) into a place that can hold one
// into what that storage owns (itypeMayHoldBorrowOwned), or a writable borrow of
// an arena. What the call does store, by its signature, is for pwCallStores to
// say
// The closure capture that is the only way the last flowCallMayStore found to
// store, for the note at its literal (loanStoreByClosure); else NULL
static ClosureInfo *flowStoreClo = NULL;
static ClosureCap *flowStoreCap = NULL;

int flowCallMayStore(FnCallNode *call, FnSigNode *sig, uint32_t i) {
    flowStoreClo = NULL;
    flowStoreCap = NULL;
    int holds = 0;
    if (call->args == NULL || i >= call->args->used)
        return 0;
    INode *lent = iexpGetTypeDcl(nodesGet(call->args, i));
    if (lent->tag != RefTag && lent->tag != VirtRefTag && lent->tag != ArrayRefTag)
        return 0;
    INode *from = ((RefNode *)lent)->vtexp;
    // A '&' parameter lends for reading, whatever the reference passed to it may write
    INode *fromparm = sig && i < sig->parms->used ? iexpGetTypeDcl(nodesGet(sig->parms, i)) : lent;
    int readonly = fromparm->tag == RefTag && !(permGetFlags(((RefNode *)fromparm)->perm) & MayWrite);
    for (uint32_t at = 0; at < call->args->used; ++at) {
        if (at == i)
            continue;
        INode *arg = nodesGet(call->args, at);
        INode *argtype = iexpGetTypeDcl(arg);
        int isref = pwIsBorrowed(argtype);
        INode *storedin = isref ? ((RefNode *)argtype)->vtexp : argtype;
        int byclosure = 0;
        ClosureInfo *clo = NULL;
        ClosureCap *cap = NULL;
        if (isref && argtype->tag == RefTag && (permGetFlags(((RefNode *)argtype)->perm) & MayWrite)
                && pwIsNoLoanMut(storedin))
            holds = 1;
        else {
            INode *parmtype = sig && at < sig->parms->used ? ((IExpNode *)nodesGet(sig->parms, at))->vtype : NULL;
            int depth = pwStoreDepth(arg, parmtype);
            if (!((depth > 1 || (depth == 1 && (!isref || itypeCarriesEndingBorrow(storedin))))
                    && itypeMayHoldBorrowOwned(storedin, from, readonly, &clo, &cap)))
                continue;
            holds = 1;
            byclosure = clo != NULL;
        }
        // A way in that is no closure's: no advice about a closure is given
        if (!byclosure) {
            flowStoreClo = NULL;
            flowStoreCap = NULL;
            return 1;
        }
        flowStoreClo = clo;
        flowStoreCap = cap;
    }
    return holds;
}

// A method's receiver was lent to what the call handed out, returned or stored:
// a borrow into a container that changes shape, whose storage a change may move
static void pwRecvShapeLent(FnCallNode *call, Place *recvpl, uint32_t recvloan) {
    INode *recvtype = iexpGetTypeDcl(nodesGet(call->args, 0));
    INode *container = recvtype->tag == RefTag || recvtype->tag == VirtRefTag
        ? itypeGetTypeDcl(((RefNode *)recvtype)->vtexp) : NULL;
    // An arena's method lends what never moves
    if (container == NULL || container->tag != StructTag || ((StructNode *)container)->lends == LendsNoLoanMut)
        return;
    if ((recvtype->tag == VirtRefTag
                // an owner lent as the receiver is followed as an owner (pwOwnerLent)
                && !(nodesGet(call->args, 0)->tag == CastTag && pwIsOwnedLent((CastNode *)nodesGet(call->args, 0))))
            || shapeChanging((StructNode *)container)) {
        pwShapeLent(recvpl, recvloan, container, 0);
        int byvalue;
        INode *vowner = pwViewOwner(nodesGet(call->args, 0), container, &byvalue);
        loanShapeOwnerSet(recvloan, vowner, byvalue);
        if (pwElemView(call, container, recvpl))
            loanElemViewSet(recvloan);
    }
}

// Past this many types within types the answer is what was found above them
#define PwWayDepth 12

// The structs being asked, so a type that reaches itself is asked once on each way down
static StructNode *pwWaysAsking[PwWayDepth + 1];
static int pwWaysNest = 0;

static int pwWays(INode *type, int depth);

int pwTypeWays(INode *type) {
    return pwWays(type, 0);
}

static int pwWays(INode *type, int depth) {
    if (type == NULL || depth > PwWayDepth || !isTypeNode(type))
        return 0;
    INode *dcl = itypeGetTypeDcl(type);
    int ways = 0;
    INode **nodesp;
    uint32_t cnt;
    switch (dcl->tag) {
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)dcl;
        // What an owner points at is held by whoever holds the owner
        if (!pwIsBorrowed(dcl))
            return pwWays(ref->vtexp, depth + 1);
        switch (loanBorrowAccess(ref->perm)) {
        case AccessBorrowUni:
            ways = PwWayWrites | PwWayUni;
            break;
        case AccessBorrowMut:
            ways = PwWayWrites;
            break;
        case AccessBorrowImm:
            ways = PwWayImm;
            break;
        default:
            return 0;
        }
        if (dcl->tag != VirtRefTag && (pwWays(ref->vtexp, depth + 1) & (PwWayUni | PwWayBeyond)))
            ways |= PwWayBeyond;
        return ways;
    }
    case ArrayTag:
        return pwWays(arrayElemType(dcl), depth + 1);
    case TTupleTag:
        for (nodesFor(((TupleNode *)dcl)->elems, cnt, nodesp))
            ways |= pwWays(*nodesp, depth + 1);
        return ways;
    case StructTag:
    {
        StructNode *st = (StructNode *)dcl;
        if (!pwCarries(dcl) || pwWaysNest > PwWayDepth)
            return 0;
        for (int i = 0; i < pwWaysNest; ++i) {
            if (pwWaysAsking[i] == st)
                return 0;
        }
        pwWaysAsking[pwWaysNest++] = st;
        for (nodelistFor(&st->fields, cnt, nodesp))
            ways |= pwWays(((IExpNode *)*nodesp)->vtype, depth + 1);
        // An enum holds whichever of its variants the value is
        if (st->derived) {
            for (nodesFor(st->derived, cnt, nodesp))
                ways |= pwWays(*nodesp, depth + 1);
        }
        --pwWaysNest;
        return ways;
    }
    default:
        return 0;
    }
}

// Can two borrows of different fields of the local 'var', or one of the whole 'var' and one
// through a field, which 'fa' and 'fb' name (a field's name; 0 for the whole), be told apart
// though what 'var' holds is one set of loans for all its fields (row 1046)? Only if 'var' holds
// each '&uni' by value, as a field of its own: then no other field can reach what it points at,
// and a field 'fa' or 'fb' that holds none, beside the whole, cannot either
int pwFieldsApart(uint32_t var, uintptr_t fa, uintptr_t fb) {
    PathVar *pv = &pathVars[var];
    if (pv->temp || pv->var == NULL || (fa == 0 && fb == 0) || fa == fb)
        return 0;
    INode *dcl = itypeGetTypeDcl(pv->var->vtype);
    if (dcl == NULL || dcl->tag != StructTag || ((StructNode *)dcl)->derived || (pwWays(dcl, 0) & PwWayBeyond))
        return 0;
    if (fa && fb)
        return 1;
    // The whole beside a field: the field must hold no '&uni', which the whole holds
    uintptr_t field = fa ? fa : fb;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&((StructNode *)dcl)->fields, cnt, nodesp)) {
        if ((uintptr_t)((FieldDclNode *)*nodesp)->namesym == field)
            return !(pwWays(((IExpNode *)*nodesp)->vtype, 0) & (PwWayUni | PwWayBeyond));
    }
    return 0;
}

// Refuse a call handed two ways to one value where one of them is by a '&uni' and they
// both write ('g(&mut r, &mut *r)' for 'r &uni List'), or one writes and the other is
// '&imm': the callee is checked as if what its '&uni' parameters point at, and what a
// '&uni' it can read reaches, were reached by no other
// The function value called counts as one more argument ('fnholds': a closure's borrows), the last.
// A closure, or a struct or object a reference points at, holds ways its type does not show, and
// the caller sees them in the loans it carries (row 1059)
static void pwArgsTwice(FnCallNode *call, FnDclNode *meth, PathSet **argsets, uint32_t nargs, PathSet *fnholds) {
    uint32_t total = fnholds ? nargs + 1 : nargs;
    PathSet *localsets[9];
    uint32_t localways[9];
    PathSet **sets = total <= 9 ? localsets : (PathSet **)memAllocBlk(total * sizeof(PathSet *));
    uint32_t *ways = total <= 9 ? localways : (uint32_t *)memAllocBlk(total * sizeof(uint32_t));
    int uni = 0;
    for (uint32_t i = 0; i < total; ++i) {
        INode *arg = i < nargs ? nodesGet(call->args, i) : call->objfn;
        sets[i] = i < nargs ? argsets[i] : fnholds;
        ways[i] = 0;
        if (sets[i] == NULL)
            continue;
        INode *type = iexpGetTypeDcl(arg);
        ways[i] = pwWays(type, 0);
        INode *dcl = type ? itypeGetTypeDcl(type) : NULL;
        int refarg = dcl && (dcl->tag == RefTag || dcl->tag == ArrayRefTag || dcl->tag == VirtRefTag) && pwIsBorrowed(dcl);
        int held = loanArgHeld(sets[i], refarg);
        ways[i] |= held | (held ? PwWayHolds : 0);
        if (loanArgHoldsTwo(sets[i], refarg, arg, i >= nargs ? LoanArgFn : meth ? i : i + 1))
            return;
        uni |= ways[i] & (PwWayUni | PwWayBeyond | PwWayHolds);
    }
    if (!uni)
        return;
    for (uint32_t j = 1; j < total; ++j) {
        for (uint32_t i = 0; i < j; ++i) {
            int writes = (ways[i] & ways[j] & PwWayWrites) != 0;
            int frozen = !writes && (((ways[i] & PwWayWrites) && (ways[j] & PwWayImm))
                    || ((ways[j] & PwWayWrites) && (ways[i] & PwWayImm)));
            if (!writes && !frozen)
                continue;
            INode *node = j < nargs ? nodesGet(call->args, j) : call->objfn;
            uint32_t anum = i >= nargs ? LoanArgFn : meth ? i : i + 1;
            uint32_t bnum = j >= nargs ? LoanArgFn : meth ? j : j + 1;
            if (loanArgsTwice(sets[i], ways[i] & PwWayUni, ways[i] & (PwWayBeyond | PwWayHolds), sets[j],
                    ways[j] & (PwWayBeyond | PwWayHolds), frozen, node, anum, bnum)
                    || loanArgsTwice(sets[j], ways[j] & PwWayUni, ways[j] & (PwWayBeyond | PwWayHolds), sets[i],
                    ways[i] & (PwWayBeyond | PwWayHolds), frozen, node, bnum, anum))
                return;
        }
    }
}

// The types a '&uni' held in a value of 'type' points at, up to 'cap' of them
static uint32_t pwUniReferents(INode *type, INode **out, uint32_t cap, uint32_t n, int depth) {
    if (type == NULL || depth > 4 || n >= cap)
        return n;
    INode *dcl = itypeGetTypeDcl(type);
    INode **nodesp;
    uint32_t cnt;
    switch (dcl->tag) {
    case RefTag:
        if (pwIsBorrowed(dcl) && loanBorrowAccess(((RefNode *)dcl)->perm) == AccessBorrowUni) {
            INode *to = itypeGetTypeDcl(((RefNode *)dcl)->vtexp);
            if (to->tag == StructTag) {
                for (uint32_t i = 0; i < n; ++i) {
                    if (out[i] == to)
                        return n;
                }
                out[n++] = to;
            }
        }
        return n;
    case TTupleTag:
        for (nodesFor(((TupleNode *)dcl)->elems, cnt, nodesp))
            n = pwUniReferents(*nodesp, out, cap, n, depth + 1);
        return n;
    case StructTag:
        if (!pwCarries(dcl))
            return n;
        for (nodelistFor(&((StructNode *)dcl)->fields, cnt, nodesp))
            n = pwUniReferents(((IExpNode *)*nodesp)->vtype, out, cap, n, depth + 1);
        return n;
    default:
        return n;
    }
}

// A reference variable lent to a call by a borrow ('peek(&r)', 'r' a '&uni Shape', the
// parameter a '&&uni Shape') whose result may borrow from it: the result is a view of what 'r'
// points at, through a name the caller has too ('*r'). The loan the borrow made is of 'r' itself,
// which a store through '*r' does not meet, so the result also holds a loan of '*r', marked as
// a view through a reference is when the view is written inline ('&**m', pwNarrowShared). A
// field, an element or another call's result reached from the result holds it as it holds the
// result's own loans. Returns the loans made, to add to the result.
static PathSet *pwViewLoans(FnCallNode *call, uint32_t argi, INode *parmtype, INode *sigrettype, PathSet *into, PathSet *result) {
    INode *ptype = itypeGetTypeDcl(parmtype);
    if (into == NULL || ptype->tag != RefTag || !pwIsBorrowed(ptype))
        return result;
    // A parameter whose own borrow is unnamed ('a: &&uni Holder') lends nothing to a result
    // written as a reference with a named lifetime ('&'a Holder'): an unnamed lifetime is one
    // name for every parameter's, and an implied bound of another parameter ('b: &'a &uni Holder'
    // makes the unnamed one outlive 'a) would otherwise tie it to the result (lifeCarry)
    INode *sigret = sigrettype ? itypeGetTypeDcl(sigrettype) : NULL;
    if (sigret && sigret->tag == RefTag && ((RefNode *)sigret)->lifename != NULL
            && ((RefNode *)ptype)->lifename == NULL)
        return result;
    INode *held = ((RefNode *)ptype)->vtexp;
    if (!(pwWays(held, 0) & PwWayUni))
        return result;
    INode *conts[4];
    uint32_t nconts = pwUniReferents(held, conts, 4, 0, 0);
    if (nconts == 0)
        return result;
    INode *rettype = iexpGetTypeDcl((INode *)call);
    INode *perm = rettype->tag == RefTag ? ((RefNode *)rettype)->perm : (INode *)roPerm;
    INode *site = nodesGet(call->args, argi);
    uint32_t seen = 0;
    for (uint32_t i = 0; i < into->cnt; ++i) {
        uint32_t entry = into->ids[i];
        if ((entry & LoanFar) || loanFromCaller(loanOf(entry)))
            continue;
        Place near = *loanPlaceOf(entry);
        // The reference variable itself, as a borrow of it lends
        if (near.deref)
            continue;
        near.deref = 1;
        near.nsteps = 0;
        near.shared = 0;
        near.sharedlen = 0;
        near.shwrite = 0;
        near.uniway = 0;
        near.owned = 0;
        near.ownwrite = 0;
        near.far = 0;
        near.ownertype = NULL;
        near.referent = NULL;
        near.slotted = NULL;
        near.slots = 0;
        near.via = 0;
        near.narrow = 0;
        near.kept = NULL;
        for (uint32_t k = 0; k < nconts; ++k) {
            uint32_t id = loanMakeView(site, &near, perm, seen++);
            if (id == 0)
                return result;
            loanShapeRefView(id, conts[k]);
            result = pathSetAdd(result, id);
        }
    }
    return result;
}

// The caller's half of the lifetime rule (row 1207): an argument lends a borrow whose path passes
// through a shared 'mut' owner, and another is a closure not marked '+ ShapeKeeping' (erased, by
// reference or by value, or within what is handed over). The closure may hold that owner and store
// over what the borrow is into, which the callee, seeing an ordinary borrow and an erased closure,
// cannot say; the caller sees both. Asked of every call, whether the borrow is used after it or not
static int pwClosureArgs(FnCallNode *call, FnDclNode *meth, PathSet **argsets, uint32_t nargs) {
    for (uint32_t i = 0; i < nargs; ++i) {
        uint32_t loan = argsets[i] ? loanSharedView(argsets[i]) : 0;
        if (!loan)
            continue;
        for (uint32_t m = 0; m < nargs; ++m) {
            if (m == i || !reshapeHandsClosure(iexpGetTypeDcl(nodesGet(call->args, m))))
                continue;
            loanClosureArgReport(nodesGet(call->args, m > i ? m : i), loan, meth ? i : i + 1, meth ? m : m + 1);
            return 1;
        }
    }
    return 0;
}

// An '&imm x[i]' that type check lowered to a call of '[]' gave its result 'imm' where the
// signature's says only 'ro' (fnCallImmIndexRetype). That holds only where the element is in
// the receiver's own block: the same proof as pwElemView (a struct the container holds only in
// the block its pointer field points at, the call handed no other borrow the element could
// come from, no 'var' global reaching the element's type), and stricter in one place: the
// field is a pointer ('*T', storage the container owns), not a reference, which points at
// storage some other holder owns and may write ('Holder's '&mut' field). Where a '[]' may lend
// anything else, 'imm' would be promised of what changes under the caller: refused. The
// receiver being 'imm' is what type check accepted.
static void pwImmIndexCheck(FnCallNode *call) {
    if (!(call->flags & FlagIndex) || call->args == NULL || call->args->used == 0
            || !isNameUseNode(call->objfn) || call->vtype == NULL)
        return;
    INode *rt = iexpGetTypeDcl((INode *)call);
    if (rt->tag != RefTag || itypeGetTypeDcl(((RefNode *)rt)->perm) != (INode *)immPerm)
        return;
    INode *fn = ((NameUseNode *)call->objfn)->dclnode;
    if (fn == NULL || fn->tag != FnDclTag || ((FnDclNode *)fn)->vtype == NULL || ((FnDclNode *)fn)->vtype->tag != FnSigTag)
        return;
    INode *sigret = itypeGetTypeDcl(((FnSigNode *)((FnDclNode *)fn)->vtype)->rettype);
    // A '[]' that says 'imm' itself is its own promise
    if (sigret->tag != RefTag || itypeGetTypeDcl(((RefNode *)sigret)->perm) == (INode *)immPerm)
        return;
    int own = !(call->flags & (FlagVDisp | FlagLvalOp));
    INode *selft = iexpGetTypeDcl(nodesGet(call->args, 0));
    INode *container = selft->tag == RefTag ? itypeGetTypeDcl(((RefNode *)selft)->vtexp) : NULL;
    INode *elem = itypeGetTypeDcl(((RefNode *)rt)->vtexp);
    if (container == NULL || container->tag != StructTag || (container->flags & TraitType) || elem == NULL
            || (elem->tag != StructTag && elem->tag != IntNbrTag && elem->tag != UintNbrTag && elem->tag != FloatNbrTag)
            || (elem->flags & TraitType))
        own = 0;
    if (own && !pwHoldsElements(container, elem))
        own = 0;
    if (own) {
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&((StructNode *)container)->fields, cnt, nodesp)) {
            INode *ft = itypeGetTypeDcl(((IExpNode *)*nodesp)->vtype);
            // (a reference field points where another holder may write, whether or not
            // reshapeReach follows it)
            if (ft != NULL && ft->tag != PtrTag
                    && (ft->tag == RefTag || ft->tag == ArrayRefTag || ft->tag == VirtRefTag || reshapeReach(ft, elem, 0) != 0))
                own = 0;
        }
    }
    for (uint32_t k = 1; own && k < call->args->used; ++k) {
        INode *arg = nodesGet(call->args, k);
        if (arg->tag != StringLitTag && !intrinsicIsSrcDefault(arg) && pwCarries(iexpGetTypeDcl(arg)))
            own = 0;
    }
    if (own && reshapeMutGlobalsReach(elem))
        own = 0;
    if (!own)
        errorMsgNode((INode *)call, ErrorImmIndexLends,
            "`[]` on this type may lend storage the container doesn't own, so `&imm` can't be given; use `&x[i]`");
}

static PathSet *pwCall(FnCallNode *call) {
    int errorsAtCall = errors;
    pwImmIndexCheck(call);
    INode *objfn = call->objfn;
    // What a function value called holds, a closure's borrows, is reached by the call too
    PathSet *fnholds = NULL;
    if (pwNamedVar(objfn) || objfn->tag == DerefTag || objfn->tag == FldAccessTag)
        fnholds = pwValue(&call->objfn, 0);
    FnDclNode *meth = pwMethod(call);
    FnSigNode *sig = pwNamedSig(call);
    int carries = pwCarries(call->vtype);
    // A result holding only ''static' borrows carries no argument's loan but
    // a global's, the receiver's own loan included
    int globalonly = carries && !itypeCarriesEndingBorrow(call->vtype);
    INode *rettype = sig ? sig->rettype : NULL;
    uint32_t mark = loanFlightMark();
    PathSet *result = NULL;
    PathSet *recvholds = NULL;
    Place recvpl;
    uint32_t recvloan = 0;
    int recvaccess = AccessRead;
    int twophase = 0;
    // What each argument carries, for a call that may store some of them
    // through another (pwCallStores)
    PathSet *localsets[8];
    uint32_t nargs = call->args == NULL ? 0 : call->args->used;
    PathSet **argsets = nargs <= 8 ? localsets : (PathSet **)memAllocBlk(nargs * sizeof(PathSet *));
    // Where each is held while the arguments after it are walked
    uint32_t localflight[8];
    uint32_t *flight = nargs <= 8 ? localflight : (uint32_t *)memAllocBlk(nargs * sizeof(uint32_t));
    // The arguments other than a receiver lent to what the call hands out as a
    // receiver is (pwLentArg): the place, the loan and the container of each
    // (as many as the call has arguments: none is left unlent past an eighth)
    Place locallentpl[8];
    uint32_t locallentloan[8];
    StructNode *locallentcnt[8];
    uint8_t localstoring[8];
    uint8_t locallentstored[8];
    Place *lentpl = locallentpl;
    uint32_t *lentloan = locallentloan;
    StructNode **lentcnt = locallentcnt;
    uint8_t *storingv = localstoring;
    uint8_t *lentstoredv = locallentstored;
    if (nargs > 8) {
        lentpl = (Place *)memAllocBlk(nargs * sizeof(Place));
        lentloan = (uint32_t *)memAllocBlk(nargs * sizeof(uint32_t));
        lentcnt = (StructNode **)memAllocBlk(nargs * sizeof(StructNode *));
        storingv = (uint8_t *)memAllocBlk(nargs);
        lentstoredv = (uint8_t *)memAllocBlk(nargs);
    }
    memset(lentloan, 0, nargs * sizeof(uint32_t));
    memset(lentcnt, 0, nargs * sizeof(StructNode *));
    // The arguments a borrow into which the call may store through another
    // (flowCallMayStore), a byte each
    memset(storingv, 0, nargs);
    memset(lentstoredv, 0, nargs);
    int anystoring = 0;
    // In the order generation makes them: a receiver or a borrow of a plain
    // path before a seam another argument holds is made after it (awaitOrder)
    uint32_t localorder[8];
    uint32_t *order = pwOrder(call->args, localorder);
    // A method of an arena, handed a writable borrow of it (pwCallStores)
    int arenaarg = 0;
    if (meth && nargs > 1) {
        INode *rt = iexpGetTypeDcl(nodesGet(call->args, 0));
        arenaarg = pwIsBorrowed(rt) && rt->tag == RefTag && (permGetFlags(((RefNode *)rt)->perm) & MayWrite)
            && pwIsNoLoanMut(((RefNode *)rt)->vtexp);
    }
    for (uint32_t k = 0; k < nargs; ++k) {
        uint32_t argi = order[k];
        INode **argsp = &nodesGet(call->args, argi);
        PathSet *carried;
        // May the call hand out a borrow into what this argument points at: as its
        // result, or stored through another argument?
        int maystore = pathLoans && flowCallMayStore(call, sig, argi);
        int handsout = carries || maystore;
        // The note is given only where storing is the one way out: a result that
        // carries borrows could hold it with no closure in sight
        ClosureInfo *storeclo = maystore && !carries ? flowStoreClo : NULL;
        ClosureCap *storecap = flowStoreCap;
        Name *storefn = meth ? meth->namesym
            : isNameUseNode(call->objfn) ? ((NameUseNode *)call->objfn)->namesym : NULL;
        if (maystore) {
            storingv[argi] = 1;
            anystoring = 1;
        }
        if (meth && argi == 0) {
            carried = pwReceiver(call, meth, &recvpl, &recvloan, &recvaccess);
            if (carries && pathLoans && recvloan && !sig) {
                FnDclNode *tiedfn = pwTiedCallee(call);
                if (tiedfn)
                    loanTiedBy(recvloan, tiedfn);
            }
            if (storeclo && recvloan)
                loanStoreBy(recvloan, storeclo, storecap, storefn);
            twophase = recvloan && pwTwoPhase(recvaccess);
            flight[argi] = loanFlightPushOf(carried, twophase ? recvloan : 0, *argsp);
            recvholds = carried;
            argsets[argi] = carried;
            continue;
        }
        INode *parmtype = NULL;
        StructNode *lentcont = handsout && pathLoans ? pwLentArg(call, argi, &parmtype) : NULL;
        if (lentcont) {
            // A reference to a collection that changes shape, which what the call hands
            // out may hold a borrow into: lent as a method's receiver is
            int access;
            carried = pwLendRef(argsp, parmtype, 0, 0, &lentpl[argi], &lentloan[argi], &access);
            lentcnt[argi] = lentcont;
        }
        else if (handsout && pathLoans && pwLentByName(call, argi, &parmtype)) {
            int access;
            carried = pwLendRef(argsp, parmtype, 0, 0, &lentpl[argi], &lentloan[argi], &access);
            // Copied out of what a call lent ('rs[0]' of a list), it drops that
            // call's loans as a read of it would (pwSlotRead)
            INode *read = pwReadPlace(*argsp);
            if (read && read->tag == DerefTag)
                carried = pwSlotRead((StarNode *)read, carried);
        }
        else {
            INode *savedvalue = pwArenaValue;
            pwArenaValue = NULL;
            if (arenaarg && argi > 0 && !itypeDropReadsBorrow(iexpGetTypeDcl(*argsp)))
                pwArenaValue = *argsp;
            carried = pwValue(argsp, 1);
            pwArenaValue = savedvalue;
        }
        if (storeclo && lentloan[argi])
            loanStoreBy(lentloan[argi], storeclo, storecap, storefn);
        else if (storeclo) {
            for (uint32_t n = 0; carried && n < carried->cnt; ++n)
                loanStoreBy(loanOf(carried->ids[n]), storeclo, storecap, storefn);
        }
        flight[argi] = loanFlightPushOf(carried, 0, *argsp);
        if (carries && pathLoans && !sig) {
            FnDclNode *tiedfn = pwTiedCallee(call);
            if (tiedfn)
                loanTiedAt(carried, *argsp, tiedfn);
        }
        if (carries)
            result = pathSetUnion(result, pwArgCarriesResult(sig, argi, rettype, carried, globalonly));
        argsets[argi] = carried;
    }
    // What an argument was given by a store a later one made (pwLentGains).
    // The receiver's reaches the result with the receiver's own, below
    for (uint32_t i = 0; i < nargs; ++i) {
        PathSet *gain = loanFlightGained(flight[i]);
        if (gain == NULL)
            continue;
        argsets[i] = pathSetUnion(argsets[i], gain);
        if (meth && i == 0)
            recvholds = argsets[0];
        else if (carries)
            result = pathSetUnion(result, pwArgCarriesResult(sig, i, rettype, gain, globalonly));
    }
    // Not where walking the arguments already refused something ('two(&uni s[i], &uni s[j])'):
    // that says it, and one fault is reported once
    if (pathLoans && (nargs > 1 || fnholds || nargs) && errors == errorsAtCall)
        pwArgsTwice(call, meth, argsets, nargs, fnholds);
    int closurefault = 0;
    if (pathLoans && nargs > 1 && errors == errorsAtCall)
        closurefault = pwClosureArgs(call, meth, argsets, nargs);
    if (pathLoans && (sig || lifeStaticBoundSeen)) {
        // A signature naming no lifetime may still bound one by ''static'
        FnSigNode *callsig = sig ? sig : (FnSigNode *)iexpGetDerefTypeDcl(call->objfn);
        if (callsig->tag == FnSigTag && (sig || callsig->lifestatic))
            pwStaticArgs(call, callsig, argsets);
    }
    // A callee handed a writable borrow of a reference variable, or a value holding
    // one, may change what that reference points at
    if (pathLoans && errors == errorsAtCall) {
        for (uint32_t i = 0; i < nargs; ++i) {
            if (pwCopiesWriter(iexpGetTypeDcl(nodesGet(call->args, i))))
                pwAccessBeyond(argsets[i], NULL, AccessBorrowMut,
                    meth && i == 0 ? nodesGet(call->args, 0) : (INode *)call);
        }
        if (fnholds && pwCopiesWriter(iexpGetTypeDcl(call->objfn)))
            pwAccessBeyond(fnholds, NULL, AccessBorrowMut, (INode *)call);
    }
    // The receiver's borrow activated: against what the other arguments carry,
    // and then as the access it is, against every loan still held
    if (twophase)
        loanFlightActivate(mark, recvloan, recvaccess, nodesGet(call->args, 0));
    loanFlightPop(mark);
    if (twophase)
        pwAccess(&recvpl, recvaccess, nodesGet(call->args, 0));
    // What the call stored through an argument
    PathSet *stored = NULL;
    if (pathLoans) {
        stored = pwCallStores(call, argsets, recvloan ? &recvpl : NULL);
        pwCallMoves(call, sig, recvloan ? &recvpl : NULL);
        if (errors == errorsAtCall)
            pwGlobalHanded(call, argsets);
        // (not where pwClosureArgs refused the call already: the same fault is reported once)
        if (loanShapeCount() && !closurefault)
            pwShapeCall(call, meth, recvloan ? &recvpl : NULL, argsets, nargs, recvloan, fnholds);
        // 'mem.finalize', whose death no call names
        INode *fndcl = isNameUseNode(call->objfn) ? ((NameUseNode *)call->objfn)->dclnode : NULL;
        if (fndcl && fndcl->tag == FnDclTag && ((FnDclNode *)fndcl)->value && ((FnDclNode *)fndcl)->value->tag == IntrinsicTag
                && ((IntrinsicNode *)((FnDclNode *)fndcl)->value)->intrinsicFn == FinalizeIntrinsic)
            pwShapeReleased((INode *)call, ((IntrinsicNode *)((FnDclNode *)fndcl)->value)->typearg, PwDeath,
                nargs > 0 ? argsets[0] : NULL);
        pwStoreMarksApply();
    }
    // What is stored is handed out as a result is (below), and so followed once
    // the call itself has been asked what it may reshape: the receiver's loan
    // and each lent argument's that is among it
    int recvstored = meth && recvloan && storingv[0] && pathSetHasLoan(stored, recvloan);
    for (uint32_t i = 0; i < nargs; ++i) {
        if (lentloan[i] && lentcnt[i] && storingv[i] && pathSetHasLoan(stored, lentloan[i])) {
            lentstoredv[i] = 1;
            // A function value called by no name (a field's, a result's) names none
            if (isNameUseNode(call->objfn))
                loanReturnedBy(lentloan[i], ((NameUseNode *)call->objfn)->namesym);
        }
    }
    if (!carries) {
        if (recvstored) {
            loanReturnedBy(recvloan, ((NameUseNode *)call->objfn)->namesym);
            pwRecvShapeLent(call, &recvpl, recvloan);
        }
        for (uint32_t i = 0; i < nargs; ++i) {
            if (lentstoredv[i])
                pwShapeLent(&lentpl[i], lentloan[i], (INode *)lentcnt[i], 1);
        }
        return NULL;
    }
    uint32_t recvown = recvloan;
    if (recvloan) {
        INode *recvtype = iexpGetTypeDcl(nodesGet(call->args, 0));
        INode *container = recvtype->tag == RefTag ? itypeGetTypeDcl(((RefNode *)recvtype)->vtexp) : NULL;
        uint8_t lends = container && container->tag == StructTag ? ((StructNode *)container)->lends : LendsLoaned;
        INode *rettype = iexpGetTypeDcl((INode *)call);
        if (lends == LendsNoLoanMut || (lends == LendsNoLoanRead && rettype->tag == RefTag
                && !(permGetFlags(((RefNode *)rettype)->perm) & MayWrite))) {
            // The receiver's own loan ends with the call; what its root holds stays
            PathVar *pv = &pathVars[recvpl.var];
            uint32_t pin = loanMake((INode *)call, &recvpl, (INode *)opaqPerm);
            loanReturnedBy(pin, ((NameUseNode *)call->objfn)->namesym);
            recvholds = pathSetAdd(pv->holder ? pv->holds : NULL, pin);
        }
        else
            loanReturnedBy(recvloan, ((NameUseNode *)call->objfn)->namesym);
    }
    PathSet *fromrecv = NULL;
    PathSet *beforerecv = result;
    if (meth) {
        fromrecv = pwArgCarriesTo(sig, 0, rettype, recvholds, globalonly);
        // A container that changes shape (a list, a string, a struct holding
        // one: shapeinfer.h) may move its elements when it changes. A borrow or
        // cursor its method returns, or stores through an argument, carries the
        // receiver's loan, and that loan freezes the place the receiver was
        // reached through while it is used, as a local is frozen though the path
        // is shared: the same path may not be changed. Another name for the same
        // value changing it is asked of every call made while the borrow is held
        // (pwShapeCall), where the place is reached through a path others may
        // write by.
        if (recvloan && (pathSetHasLoan(fromrecv, recvloan) || recvstored))
            pwRecvShapeLent(call, &recvpl, recvloan);
        result = pathSetUnion(result, pwArgCarriesResult(sig, 0, rettype, recvholds, globalonly));
    }
    // The same for a reference any other argument was handed, where the result or
    // what was stored may hold a borrow into what that reference points at
    // (shapeinfer.h): the path it was reached through is frozen while that is
    // used, and a change through another name is asked of every call made
    // meanwhile
    for (uint32_t i = 0; i < nargs; ++i) {
        if (lentloan[i] && lentcnt[i]
                && (pathSetHasLoan(pwArgCarriesTo(sig, i, rettype, argsets[i], globalonly), lentloan[i])
                    || lentstoredv[i])) {
            // A method is named for what it hands out of an argument, as of its receiver
            if (meth)
                loanReturnedBy(lentloan[i], ((NameUseNode *)call->objfn)->namesym);
            pwShapeLent(&lentpl[i], lentloan[i], (INode *)lentcnt[i], 1);
        }
    }
    // The loans this call made of its own receiver and lent arguments, for a read through its
    // result (pwSlotRead)
    pwOwnCall = call;
    pwOwnCnt = 0;
    if (recvloan)
        pwOwnLoans[pwOwnCnt++] = recvloan;
    for (uint32_t i = 0; i < nargs; ++i) {
        if (lentloan[i] && pwOwnCnt < sizeof(pwOwnLoans) / sizeof(pwOwnLoans[0]))
            pwOwnLoans[pwOwnCnt++] = lentloan[i];
    }
    // What an argument reaches through a shared owner, which its result may borrow
    PathSet *reachrecv = NULL;
    FnSigNode *calleesig = pathLoans ? (FnSigNode *)iexpGetDerefTypeDcl(call->objfn) : NULL;
    if (calleesig && calleesig->tag == FnSigTag) {
        for (uint32_t i = 0; i < nargs && i < calleesig->parms->used; ++i) {
            // An arena's method lends what never moves
            if (meth && i == 0 && recvown && recvholds != argsets[0])
                continue;
            int covered = (meth && i == 0 && recvown) || (lentloan[i] && lentcnt[i]);
            PathSet *into = pwArgCarriesTo(sig, i, sig ? sig->rettype : NULL,
                meth && i == 0 ? recvholds : argsets[i], globalonly);
            PathSet *beforeshared = result;
            if (!(meth && i == 0))
                result = pwViewLoans(call, i, iexpGetTypeDcl(nodesGet(calleesig->parms, i)), calleesig->rettype,
                    into, result);
            result = pwReachShared(call, i, iexpGetTypeDcl(nodesGet(calleesig->parms, i)),
                ((IExpNode *)call)->vtype, into, covered, 0, result, NULL);
            // The loans this call made of what its receiver reaches (row 1042)
            if (meth && i == 0) {
                for (uint32_t k = 0; result && k < result->cnt; ++k) {
                    if (!pathSetHas(beforeshared, result->ids[k]))
                        reachrecv = pathSetAdd(reachrecv, result->ids[k]);
                }
            }
        }
    }
    // An element reference ('ls[i]', '&mut ls[i]': the receiver's '[]' or '&[]' handing back a
    // reference) points into the receiver, and where it points is what the receiver lent as
    // near loans: this call's own loan of the receiver, and, where the receiver was reached
    // through a reference, the loans that reference points at ('self.stack[i]' in a method:
    // the borrow the caller lent through 'self'). Those are not what the element holds, made
    // far: the call's loan is fresh, so nothing held before it can be it, and the call could
    // have put it into the element only by storing through another argument (checked above),
    // or into the receiver itself, which a callee's own body refuses (loanSelfStore). What
    // the receiver lent far, what the elements hold, stays far. Made far too, they would be
    // what a method called on the element ('ls[i].get()', whose result names only the
    // element's own lifetime 'a) is given as what the element holds
    // (Row 1042: the loans this call made of what its receiver reaches, 'reachrecv', are fresh
    // too, and where the receiver points the same way)
    if (meth && recvloan && (call->flags & FlagIndex) && !(call->flags & FlagRange) && nargs <= 8
            && !anystoring && pathSetHas(result, recvloan)) {
        INode *elemtype = iexpGetTypeDcl((INode *)call);
        if (elemtype->tag == RefTag && pwIsBorrowed(elemtype)) {
            PathSet *pointsat = NULL;
            for (uint32_t i = 0; i < result->cnt; ++i) {
                uint32_t e = result->ids[i];
                // Near only and untagged, and from the receiver alone: not also held far, nor
                // carried by another argument
                if ((e & (LoanFar | LoanTagMask)) || pathSetHas(result, e | LoanFar) || !(pathSetHas(fromrecv, e) || pathSetHas(reachrecv, e))
                        || pathSetHasLoan(beforerecv, e))
                    continue;
                pointsat = pathSetAdd(pointsat, e);
            }
            if (pathSetHas(pointsat, recvloan)) {
                PathSet *rest = result;
                for (uint32_t i = 0; i < pointsat->cnt; ++i)
                    rest = pathSetWithout(rest, pointsat->ids[i]);
                return pathSetUntagged(pathSetUnion(pathSetUnsure(rest), pointsat));
            }
        }
    }
    // A generic's instance whose slots the signature tells apart keeps the tags the arguments
    // were given (pwArgCarriesResult): a loan with none may be in any slot
    if (sig && rettype && lifeTpSlotted(rettype))
        return pathSetUnsure(result);
    // What the result's borrows point at may be anything its arguments reach
    // ('h.r' returned from '&h'): every loan both near and far, and of no
    // struct's slot
    return pathSetUntagged(pathSetUnsure(result));
}

// The variable at the root of a path of fields and elements, as the node that
// names it, or NULL
static INode *pwRootNode(INode *lval) {
    while (!pwNamedVar(lval)) {
        if (lval->tag == FldAccessTag || lval->tag == ArrIndexTag)
            lval = ((FnCallNode *)lval)->objfn;
        else
            return NULL;
    }
    return lval;
}

// A value 'val' carrying 'holds' is stored in a field or element of a local
// aggregate, at 'lval': the aggregate is one value that now holds it beside
// what it held, so the two are asked what a literal's parts are
// (pwJoinStores), in both directions: the value as a way to store what the
// aggregate holds, and the aggregate as a way to store the value. A store
// through a reference ('c.h.p = x', 'pl->deref') is asked by pwStoreEscapes.
static void pwJoinField(INode *lval, Place *pl, INode *val, PathSet *holds) {
    if (!pathLoans || pl->deref || pl->nsteps == 0 || val == NULL || holds == NULL || holds->cnt == 0)
        return;
    INode *root = pwRootNode(lval);
    if (root == NULL)
        return;
    INode *parts[2] = { val, root };
    PathSet *sets[2] = { holds, pathVars[pl->var].holds };
    pwJoinStores(lval, parts, sets, 2);
}

// Store a value carrying 'holds' into an lval. 'rvalp' is the value's slot,
// or NULL where the value is one element of another (a destructuring).
// 'flight' is where the value is held until it is stored, or LoanNoFlight:
// what the walk of the place, or the store of another element, gives it
static void pwStore(INode **lvalp, PathSet *holds, INode **rvalp, uint32_t flight) {
    // A '_' stores nothing: what it takes is dropped at the statement's end
    if (assignIsAnon(*lvalp)) {
        pwTempDies(*lvalp, ((IExpNode *)*lvalp)->vtype, holds);
        return;
    }
    VarDclNode *var = pwNamedVar(*lvalp);
    if (var) {
        holds = pathSetUnion(holds, loanFlightGained(flight));
        if (var->namesym == anonName)
            return;
        // The whole variable is replaced: not a use of it. A holder reassigned
        // was not live before, so what its old value was pending on is dropped.
        uint32_t index = pathVar(var);
        Place pl = { index, 0, 0 };
        holds = pwStoreEscapes(*lvalp, &pl, holds, rvalp ? *rvalp : NULL);
        pwAccess(&pl, itypeNeedsFinal(var->vtype) ? AccessReplace : AccessWrite, *lvalp);
        if (pathLoans && loanShapeCount())
            pwShapeStore(*lvalp, &pl);
        // The value it holds is released as it is stored over
        int dies = !pwKeepsOld && !((*lvalp)->flags & FlagFirstAssign) && pwHoldsDying(index);
        PathSet *held = pathVars[index].holds;
        if (pathVars[index].holder) {
            pwHolderDies(index);
            pathSetFacts(index, pathSetWithoutThrough(holds, index), NULL);
            pwLentGains(index, pathVars[index].holds);
        }
        // Nor was any other variable stored over whole live before: a seam's
        // live mark on it is dropped (pwSeam)
        else if (pathVars[index].pending)
            pathSetFacts(index, pathVars[index].holds, NULL);
        // (asked once it holds the new value, which may borrow what the old one's
        // death frees)
        if (dies)
            pwShapeReleased(*lvalp, var->vtype, PwDeath, held);
        // What it held is released here, if it held anything; now it holds its value
        if (pathVars[index].tracked) {
            dropStore(index, *lvalp, rvalp);
            pathSetState(index, DropWhole);
        }
        // A match's binding by value names the matched value's own storage
        // (flowMatchInPlace): the variable owning that value holds what is
        // stored, and releases what it held, if anything, here
        else if (pathDrops && flowMatchInPlace(var)) {
            uint32_t owner = pathVar(flowDropOwner(var));
            if (pathVars[owner].tracked) {
                dropStore(owner, *lvalp, rvalp);
                pathSetState(owner, DropWhole);
            }
        }
        return;
    }
    Place pl;
    PathSet *base;
    int found = pwPlace(lvalp, &pl, &base);
    holds = pathSetUnion(holds, loanFlightGained(flight));
    if (!found) {
        pwStoreStatic(*lvalp, holds);
        if (pathLoans && loanShapeCount()) {
            pwShapeStore(*lvalp, NULL);
            pwShapeReleased(*lvalp, ((IExpNode *)*lvalp)->vtype, PwDeath, NULL);
        }
        return;
    }
    pwAccess(&pl, AccessWrite, *lvalp);
    if (pathLoans && loanShapeCount()) {
        pwShapeStore(*lvalp, &pl);
        // ('*self = value' filling an init's self releases nothing)
        if (!pwKeepsOld && !((*lvalp)->tag == DerefTag && ((*lvalp)->flags & FlagFirstAssign))
                && shapeDeathRuns(((IExpNode *)*lvalp)->vtype))
            pwShapeReleased(*lvalp, ((IExpNode *)*lvalp)->vtype, PwDeath, pwPlaceHolds(&pl, *lvalp));
    }
    // Part of a local's own value: its old value is released if the local holds one
    if (pathDrops && !pl.deref && pathVars[pl.var].tracked && flowLvalRootVar(*lvalp) == pathVars[pl.var].var) {
        dropPartUse(pl.var, *lvalp);
        dropPartStore(pl.var, *lvalp);
    }
    pwJoinField(*lvalp, &pl, rvalp ? *rvalp : NULL, holds);
    holds = pwStoreEscapes(*lvalp, &pl, holds, rvalp ? *rvalp : NULL);
    pwHandedOwned(&pl, holds);
    pwStoreInto(pl.var, pwPlaceLevel(&pl), pwPlaceLevel(&pl), pwStoreTagged(&pl, holds));
    pwStoreSharers(&pl, pwPlaceLevel(&pl), pwPlaceLevel(&pl), pwStoreTagged(&pl, holds));
}

// A compound assignment through a temporary ('x += e' is '{let tmp = &mut x; *tmp = *tmp + e}')
// borrows its place before its right side is made, and writes into it after. A plain store
// reaches its place after the value, which uses whatever the place is reached through, and so
// refuses a change of shape or variant the value made, and a move or a replacement of what the
// place is part of. The temporary is no holder, so nothing would pend on it: where one of the
// borrows it was made with is into a collection, an owner or a variant, a stand-in holds them
// all (a 'mut' borrow the place was reached through, 'let r = &mut l; r[0] += ...', names what
// a move takes away), from before the right side, and the write is its use. A place reached
// through any other borrow ('let r = &mut s; r.n += take(s)') stays where it is when what was
// borrowed is replaced, but a move takes its value away: its stand-in pends on moves alone
// (PathVar.compound 2). A place in a variable's own storage, named by the statement itself,
// has none: a move there is the tree walk's (flowAssignValue), which accepts one that gives
// the variable a new value before the write ('x += {x = 5; 1}' moves nothing). Returns the
// stand-in, or 0 for none
static uint32_t pwCompoundPlace(INode *lval) {
    if (!pathLoans || lval->tag != DerefTag)
        return 0;
    INode *ref = ((StarNode *)lval)->vtexp;
    VarDclNode *tmp = pwNamedVar(ref);
    if (tmp == NULL || tmp->namesym != tempName)
        return 0;
    PathSet *all = pathVars[pathVar(tmp)].holds;
    PathSet *holds = NULL;
    int owned = 0;
    for (uint32_t i = 0; all && i < all->cnt; ++i) {
        // (a far loan is of what the place holds, not of where the place is)
        if (all->ids[i] & LoanFar)
            continue;
        holds = pathSetAdd(holds, all->ids[i]);
        owned |= loanShapeMayMark(loanOf(all->ids[i]));
    }
    if (!owned && (holds == NULL || flowCompoundLocal(tmp)))
        return 0;
    uint32_t stand = pwStandIn(ref, holds);
    pathVars[stand].compound = owned ? 1 : 2;
    return stand;
}

static PathSet *pwAssign(AssignNode *node) {
    uint32_t compound = pwCompoundPlace(node->lval);
    PathSet *holds = pwValue(&node->rval, 1);
    // ':=' releases nothing: what is stored over is the assignment's value, released
    // where that dies
    pwKeepsOld = node->assignType == LeftAssign;
    if (compound) {
        loanUseCompound(compound, node->lval);
        pathSetFacts(compound, NULL, NULL);
    }
    if (node->lval->tag == VTupleTag) {
        INode **lvalp;
        uint32_t cnt;
        uint32_t index = 0;
        // A parallel assignment stores each value in its own slot
        Nodes *rvals = node->rval->tag == VTupleTag ? ((TupleNode *)node->rval)->elems : NULL;
        // Several values from one expression (a call's) may hold one '&mut' borrow, so each
        // name given them is another for what it borrows
        if (rvals == NULL)
            loanCopied(holds);
        // A seam in the places comes after the value is made, which is in
        // flight across it, and the indexes of every place are made next
        // (genlTerm, AssignTag)
        uint32_t mark = loanFlightMark();
        uint32_t premark = pwPreCnt;
        int early = pwSeams && awaitWithin(node->lval);
        uint32_t flight = early ? loanFlightPushOf(holds, 0, node->rval) : loanFlightPushHeld(holds, node->rval);
        if (early)
            premark = pwPreBegin(((TupleNode *)node->lval)->elems);
        for (nodesFor(((TupleNode *)node->lval)->elems, cnt, lvalp)) {
            pwStore(lvalp, holds, rvals && index < rvals->used ? &nodesGet(rvals, index) : NULL, flight);
            ++index;
        }
        pwPreCnt = premark;
        loanFlightPop(mark);
    }
    else {
        // A seam in the place comes after the value is made, which is in
        // flight across it (genlTerm, AssignTag). With none, the value is
        // still held by nothing while the place is walked
        uint32_t mark = loanFlightMark();
        uint32_t flight = pwSeams && awaitWithin(node->lval) ? loanFlightPushOf(holds, 0, node->rval)
            : pwNamedVar(node->lval) ? LoanNoFlight : loanFlightPushHeld(holds, node->rval);
        pwStore(&node->lval, holds, &node->rval, flight);
        loanFlightPop(mark);
        // The variant stored narrows the name to it from here
        VarDclNode *narrowed = (node->flags & FlagNarrowAssigned) ? pwNamedVar(node->lval) : NULL;
        if (narrowed)
            pwNarrowName((INode *)node, narrowed, 0);
    }
    pwKeepsOld = 0;
    return holds;
}

// Each side of a swap is stored over with the other's value, so each gives the other the
// loans a value read from it carries. A side that is no place, one reached through a raw
// pointer, still gives what a read of it carries; nothing is tracked as stored there
static void pwSwap(SwapNode *node) {
    INode **sides[2] = { &node->lval, &node->rval };
    uint32_t whole[2] = { 0, 0 };
    PathSet *holds[2] = { NULL, NULL };
    Place places[2];
    int found[2] = { 0, 0 };
    PathSet *bases[2] = { NULL, NULL };
    // The loans a call made itself, which what is read out of the slot it lent does not
    // carry (pwSlotRead): kept per side, as the other side's walk may make a call too
    uint32_t own[2][sizeof(pwOwnLoans) / sizeof(pwOwnLoans[0])];
    uint32_t owncnt[2] = { 0, 0 };
    int carries = pathLoans && (pwCarries(((IExpNode *)node->lval)->vtype)
        || pwCarries(((IExpNode *)node->rval)->vtype));
    // A side holding a seam reaches its place first, the other after the
    // seam, as generation does (genlTerm, SwapTag)
    int first = pwSeams && awaitWithin(node->rval) && !awaitWithin(node->lval) ? 1 : 0;
    // Both holding one, the indexes of both are walked first, the left side's
    // before the right's
    uint32_t premark = pwPreCnt;
    if (pwSeams && awaitWithin(node->lval) && awaitWithin(node->rval)) {
        Nodes *both = newNodes(2);
        nodesAdd(&both, node->lval);
        nodesAdd(&both, node->rval);
        premark = pwPreBegin(both);
    }
    // Reach both places, in the order generation makes their addresses
    for (int k = 0; k < 2; ++k) {
        int i = k ^ first;
        VarDclNode *var = pwNamedVar(*sides[i]);
        Place *pl = &places[i];
        // Both addresses are made before either element is used (genlTerm,
        // SwapTag), so the first one made is held while the other side's place
        // is walked, as a place's base is while its index is ('n.r[0usize] <->
        // x[change(m)]', pwIndexStandIn): reaching the other element is its use.
        // The loan of what an owner holds is keyed by the first side's own node:
        // the second side's index keys its own by a node of the second
        uint32_t stand = 0;
        if (k == 1 && pathLoans && !flowGateOnlyReads(*sides[i]))
            stand = pwIndexStandIn(*sides[i],
                found[first] ? pwPlaceRests(*sides[first], &places[first]) : bases[first]);
        if (stand)
            pathVars[stand].swapped = 1;
        if (var) {
            whole[i] = pathVar(var);
            pl->var = whole[i];
            pl->deref = 0;
            pl->nsteps = 0;
            pl->shared = 0;
            pl->sharedlen = 0;
            pl->shwrite = 0;
            pl->uniway = 0;
            pl->owned = 0;
            pl->ownwrite = 0;
            pl->far = 0;
            pl->use = *sides[i];
            pl->ownertype = NULL;
            pl->referent = NULL;
            pl->slotted = NULL;
            pl->slots = 0;
            pl->via = 0;
            pl->narrow = 0;
            pl->kept = NULL;
            found[i] = 1;
        }
        else {
            found[i] = pwPlace(sides[i], pl, &bases[i]);
            if ((*sides[i])->tag == DerefTag && pwReadsOwnSlot((StarNode *)*sides[i])) {
                owncnt[i] = pwOwnCnt;
                memcpy(own[i], pwOwnLoans, pwOwnCnt * sizeof(own[i][0]));
            }
            pwIndexUse(stand, *sides[i]);
            // What a reference's target holds, as it was when the address was
            // made: the other side may point the reference elsewhere
            if (found[i] && pl->deref)
                holds[i] = pwPlaceHolds(pl, *sides[i]);
        }
    }
    pwPreCnt = premark;
    // Only then is either side read and written (genlTerm, SwapTag), as in
    // the sequential form: what the walk of one side borrowed, moved or stored
    // meets the other side's write ('l <-> ls[{r = &l[0usize]; 0usize}]')
    for (int k = 0; k < 2; ++k) {
        int i = k ^ first;
        Place *pl = &places[i];
        if (!found[i]) {
            if (carries && pwCarries(((IExpNode *)*sides[i])->vtype))
                holds[i] = pwWithoutLoans(bases[i], own[i], owncnt[i]);
            continue;
        }
        if (whole[i]) {
            VarDclNode *var = pathVars[whole[i]].var;
            holds[i] = pathVars[whole[i]].holds;
            pwAccess(pl, itypeNeedsFinal(var->vtype) ? AccessReplace : AccessWrite, *sides[i]);
            pwDropUse(pl, *sides[i], 0);
            // A holder's pending conflicts go with its value, below; any
            // other variable's value is read here, which fires a seam's live
            // mark on it
            if (!pathVars[whole[i]].holder && pathVars[whole[i]].pending)
                loanUse(whole[i], *sides[i]);
        }
        else {
            pwDropUse(pl, *sides[i], 0);
            PathSet *now = pwPlaceHolds(pl, *sides[i]);
            holds[i] = pl->deref ? pathSetUnion(holds[i], now) : now;
            holds[i] = pwWithoutLoans(holds[i], own[i], owncnt[i]);
            pwAccess(pl, AccessWrite, *sides[i]);
        }
    }
    // Each side's '&mut' borrow is read out into the other side, so what it borrows has
    // another name from here on, as a copy ('q = p') gives it (pwPlaceValue): a view held
    // through the first name is now one that a store by the other can reshape
    if (pathLoans) {
        for (int i = 0; i < 2; ++i) {
            if (pwCopiesWriter(((IExpNode *)*sides[i])->vtype)
                    && !(found[i] && loanVarIsMade(pathVars[places[i].var].var)))
                loanCopied(holds[i]);
        }
        // A '&uni' reference moved into the other side takes what it points at to a new name,
        // as 'q = p' does by reborrowing it: a view held through the old name is refused when
        // it is used again, as that reborrow's access refuses it (a swap is no reborrow)
        for (int i = 0; i < 2; ++i) {
            INode *reftype = iexpGetTypeDcl(*sides[i]);
            if (found[i] && reftype->tag == RefTag && pwIsBorrowed(reftype) && !pwMayAlias(reftype)) {
                Place target;
                pwRefTarget(&target, &places[i], reftype);
                pwAccess(&target, AccessBorrowUni, *sides[i]);
            }
        }
    }
    // A side that is not a local named whole is stored over: through another name, it
    // could reshape a value a borrow is into
    if (pathLoans && loanShapeCount()) {
        for (int i = 0; i < 2; ++i)
            pwShapeStore(*sides[i], found[i] ? &places[i] : NULL);
    }
    // Each side is a store of the other's value. A side that is part of a
    // holder ('h.r', 'a[1]', 'g.h.r') is stored into as pwStore stores into
    // one: the holder there holds the other side's loans from here on, so
    // 'h.r <-> t' keeps what 't' borrowed alive while 'h' is used.
    for (int i = 0; i < 2; ++i) {
        if (!found[i]) {
            pwStoreStatic(*sides[i], holds[1 - i]);
            continue;
        }
        if (!whole[i])
            pwJoinField(*sides[i], &places[i], *sides[1 - i], holds[1 - i]);
        PathSet *stored = pwStoreEscapes(*sides[i], &places[i], holds[1 - i], NULL);
        if (!whole[i]) {
            int level = pwPlaceLevel(&places[i]);
            pwHandedOwned(&places[i], stored);
            pwStoreInto(places[i].var, level, level, pwStoreTagged(&places[i], stored));
            pwStoreSharers(&places[i], level, level, pwStoreTagged(&places[i], stored));
        }
    }
    // Two holders exchange what they hold, and what each is pending on goes
    // with its value; a part of a holder gains what the other side held
    PathSet *pending0 = whole[0] ? pathVars[whole[0]].pending : NULL;
    PathSet *pending1 = whole[1] ? pathVars[whole[1]].pending : NULL;
    for (int i = 0; i < 2; ++i) {
        uint32_t other = 1 - i;
        if (whole[i] && pathVars[whole[i]].holder) {
            if (whole[other])
                pathSetFacts(whole[i], holds[other], i == 0 ? pending1 : pending0);
            else
                pathSetFacts(whole[i], pathSetUnion(holds[i], holds[other]), pathVars[whole[i]].pending);
            pwLentGains(whole[i], holds[other]);
        }
    }
}

// A variable declared: it holds what its initializer carries
// The parameter whose shared owner ('Rc') the local 'var' is a copy of ('let r = h'), through
// any chain of such copies: its index, else 0. What the copy reaches, the parameter reaches
// (PathVar.viaparm)
static uint32_t pwCopiedParm(VarDclNode *var) {
    INode *type = var->vtype;
    if (type == NULL || type->tag != RefTag || pwIsBorrowed(type) || !pwMayAlias(type))
        return 0;
    INode *value = var->value;
    while (value && value->tag == RefCountTag)
        value = ((RefCountNode *)value)->exp;
    if (value == NULL || !isNameUseNode(value) || !isExpNode(value))
        return 0;
    INode *dcl = ((NameUseNode *)value)->dclnode;
    if (dcl == NULL || dcl->tag != VarDclTag || (dcl->flags & FlagStatic))
        return 0;
    uint32_t src = pathVar((VarDclNode *)dcl);
    return pwIsParm((VarDclNode *)dcl) ? src : pathVars[src].viaparm;
}

static void pwVarDcl(VarDclNode *var) {
    // A static's storage outlives every call, as a global's does
    if (var->flags & FlagStatic)
        return;
    uint32_t index = pathVar(var);
    if (ndecls == declcap)
        decls = (uint32_t *)pathGrow(decls, &declcap, sizeof(uint32_t));
    decls[ndecls++] = index;
    if (var->namesym == tempLocalName && pwIsGuard(var))
        pwSawGuard = 1;
    // Nor does what its name was narrowed to, on an earlier pass
    if (pathVars[index].narrow)
        pathSetFacts(pathVars[index].narrow, NULL, NULL);
    // It holds nothing until its value is stored, again on each pass of a loop
    if (pathVars[index].tracked)
        pathSetState(index, DropUninit);
    PathSet *holds = NULL;
    if (var->value) {
        // An operator changing a value in place through a borrow it keeps in a
        // temporary writes it: 'x += 1' is '{let tmp = &mut x; *tmp = *tmp + 1}',
        // and 'v <- (a, b)' appends each element through one
        pathVars[index].initing = 1;
        if (var->namesym == tempName && var->value->tag == BorrowTag)
            holds = pwBorrow(var->value, 1);
        else
            holds = pwStaticOnly(var->value, var->vtype, NULL, NULL, pwValue(&var->value, 1));
        pathVars[index].initing = 0;
    }
    pathVars[index].viaparm = var->value ? pwCopiedParm(var) : 0;
    if (pathVars[index].holder)
        pathSetFacts(index, holds, NULL);
    // That temporary is no holder, but what is borrowed through it carries its
    // borrow: 'v <- (a, b)' returns a borrow of 'v' (pwLend)
    else if (var->namesym == tempName && holds != pathVars[index].holds) {
        pathLogVar(index);
        pathVars[index].holds = holds;
    }
    if (var->value && pathVars[index].tracked)
        pathSetState(index, DropWhole);
}

// The variables declared since 'from' leave scope, the last declared first.
// Each holder among them dies -- its finalizer's use of what it holds, then
// what it was pending on is dropped -- and each variable ends, which is an
// access conflicting with any loan of it a holder still alive holds: one
// declared outside, or before it here and finalized after it
static void pwScopeEnd(uint32_t from) {
    for (uint32_t i = ndecls; i > from; --i) {
        uint32_t index = decls[i - 1];
        PathVar *pv = &pathVars[index];
        // Its value dies here: asked once the variable holds nothing
        int dies = pwDiesAtExit(index);
        PathSet *held = pv->holds;
        pwSelfBorrowDeath(index, held);
        if (pv->holder && (pv->holds || pv->pending)) {
            pwHolderDies(index);
            pathSetFacts(index, NULL, NULL);
        }
        else if (pv->holds || pv->pending) {
            pathLogVar(index);
            pv->holds = NULL;
            pv->pending = NULL;
        }
        if (dies) {
            VarDclNode *var = pathVars[index].var;
            pwShapeReleased((INode *)var, var->vtype, PwDeath, held);
            pv = &pathVars[index];
        }
        if (pv->loans) {
            Place pl = { index, 0, 0 };
            pwAccess(&pl, AccessEnd, (INode *)pv->var);
        }
        // Out of scope, it holds nothing on any path, so the paths leaving it
        // agree about it where they join
        if (pathVars[index].state)
            pathSetState(index, 0);
    }
}

// The same, as a block hands on 'value': it is still being made, so a variable
// ending while it carries a loan of it is reported at once, whether it goes to
// a new holder ('let h = { let x = ..; H(&x) }') or is used where the block
// stands ('*{ let x = ..; &x }'). A block whose value is not used ends in ';'
// (ErrorTailOpen) and has none (pwStmts)
static void pwScopeEndHanding(uint32_t from, PathSet *value) {
    uint32_t mark = loanFlightMark();
    loanFlightPush(value, 0);
    pwScopeEnd(from);
    loanFlightPop(mark);
}

// The parameters of the function being walked: variables of its block
static Nodes *pwParms = NULL;

// Control leaves the function to its caller at 'exit', a 'return' or a
// generator's 'yield': what the body stored through a parameter the caller
// reads from here on (it outlives the function), so a conflict a later change
// made with a borrow stored there fires as a use of the holder would
static void pwHandedBack(INode *exit) {
    if (!pathLoans)
        return;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(pwParms, cnt, nodesp)) {
        uint32_t index = pathVar((VarDclNode *)*nodesp);
        if (pathVars[index].handed)
            loanHandedBack(index, pathVars[index].handed, exit);
    }
}

// A parameter taken by value dies at a 'return' holding a borrow into its own storage, as a local
// does at its scope's end (pwSelfBorrowDeath); parameters are not on the stack of declarations
// the loan walk ends
static void pwParmSelfDeaths(void) {
    INode **nodesp;
    uint32_t cnt;
    if (!pathLoans)
        return;
    for (nodesFor(pwParms, cnt, nodesp)) {
        uint32_t index = pathVar((VarDclNode *)*nodesp);
        pwSelfBorrowDeath(index, pathVars[index].holds);
    }
}

// A 'return' releases its temporaries and every variable after the value it hands
// back, and what it stored through a parameter, is on its way to the caller: each
// release is asked of those borrows, which the caller reads when all have run
static void pwReturnReleases(uint32_t tempmark, PathSet *carried) {
    if (!pathLoans || loanShapeCount() == 0)
        return;
    PathSet *leaving = carried;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(pwParms, cnt, nodesp)) {
        uint32_t index = pathVar((VarDclNode *)*nodesp);
        leaving = pathSetUnion(leaving, pathVars[index].handed);
    }
    if (leaving == NULL)
        return;
    uint32_t mark = loanFlightMark();
    loanFlightPush(carried, 0);
    pwOnlyLoans = leaving;
    for (uint32_t i = ntemps; i > tempmark; --i) {
        if (temps[i - 1] & PwTempDying)
            pwTempRelease(temps[i - 1] & ~PwTempDying);
    }
    for (uint32_t i = ndecls; i > 0; --i) {
        uint32_t index = decls[i - 1];
        if (pwDiesAtExit(index)) {
            VarDclNode *var = pathVars[index].var;
            pwShapeReleased((INode *)var, var->vtype, PwDeath, pathVars[index].holds);
        }
    }
    // A parameter taken by value dies here too
    for (nodesFor(pwParms, cnt, nodesp)) {
        uint32_t index = pathVar((VarDclNode *)*nodesp);
        if (pwDiesAtExit(index))
            pwShapeReleased(*nodesp,((VarDclNode *)*nodesp)->vtype, PwDeath, pathVars[index].holds);
    }
    pwOnlyLoans = NULL;
    loanFlightPop(mark);
}

// A scope's exit, which releases each variable declared since 'from': what
// each may hold here is recorded for its release
static void pwExit(INode *exit, uint32_t from) {
    if (pathDrops && ndecls > from)
        dropExit(exit, &decls[from], ndecls - from);
}

// A 'break' or 'continue' to 'target', handing it 'value': the blocks it
// leaves end, and the state goes to the target
static void pwJump(BlockNode *target, PathSet *value, int iscontinue, INode *exit) {
    uint32_t f = nframes;
    while (f > 0 && frames[f - 1].blk != target)
        --f;
    if (f == 0) {
        dead = 1;
        return;
    }
    PathFrame *frame = &frames[f - 1];
    pwExit(exit, frame->declstart);
    if (frame->dropped)
        value = NULL;
    pwScopeEndHanding(frame->declstart, value);
    PathDelta *delta = pathDelta(frame->mark, value);
    if (iscontinue)
        frame->loops = pathDeltaPush(frame->loops, delta);
    else
        frame->exits = pathDeltaPush(frame->exits, delta);
    dead = 1;
}

// 'node' is a statement's whole value, which is discarded. A 'try' block's last
// line is its success and has no ';' to say so, so where the block stands says it:
// then it hands nothing on, by its end or by a '?'. Not where dropping the value
// runs a finalizer, which runs after the block's locals have ended
static void pwDiscards(INode *node) {
    if (node->tag == BlockTag && (node->flags & FlagTry) && !itypeNeedsFinal(((IExpNode *)node)->vtype))
        pwDroppedTry = (BlockNode *)node;
}

// Walk a block's statements, stopping where the path jumps away. Returns the
// value its final expression hands back, unless it is a loop's, which loops;
// 'move' says that value goes to a new holder.
static PathSet *pwStmts(BlockNode *blk, int move) {
    PathSet *value = NULL;
    INode **nodesp;
    uint32_t cnt;
    // An operator's rewrite keeps every statement's temporaries to its end, as
    // generation does (FlagKeepTemps)
    int keeptemps = blk->flags & FlagKeepTemps;
    uint32_t blocktempmark = ntemps;
    for (nodesFor(blk->stmts, cnt, nodesp)) {
        if (dead || pwRefused)
            break;
        // The temporaries a statement makes die at its end, a value it hands
        // on still carrying what it borrowed of them
        uint32_t tempmark = keeptemps ? blocktempmark : ntemps;
        switch ((*nodesp)->tag) {
        case VarDclTag:
            pwVarDcl((VarDclNode *)*nodesp);
            break;
        case SwapTag:
            pwSwap((SwapNode *)*nodesp);
            break;
        case BreakTag:
        {
            BreakRetNode *brk = (BreakRetNode *)*nodesp;
            PathSet *brkval = brk->exp->tag == NilLitTag ? NULL : pwValue(&brk->exp, 1);
            pwTempsEnd(tempmark, brkval);
            pwJump(brk->block, brkval, 0, *nodesp);
            break;
        }
        case ContinueTag:
            pwJump(((BreakRetNode *)*nodesp)->block, NULL, 1, *nodesp);
            break;
        case ReturnTag:
        {
            // What it hands the caller may carry no borrow of this function's
            // own storage, whatever its type, and of what the caller lent,
            // only what a parameter sharing a lifetime with the result lent.
            // Then every variable, a local of this function, dies with it.
            BreakRetNode *ret = (BreakRetNode *)*nodesp;
            PathSet *carried = NULL;
            if (ret->exp && ret->exp != unknownType && isExpNode(ret->exp)) {
                carried = pwValue(&ret->exp, 1);
                pwNoteReach(carried, PwReachReturned);
                uint32_t local = loanLocalIn(carried);
                uint32_t apart;
                if (local)
                    loanEscape(ret->exp, local, LoanEscapeReturn);
                else if ((apart = loanCallerApart(pwSig, carried, pwSig->rettype)))
                    loanApart(ret->exp, apart, NULL, LoanEscapeReturn);
                else
                    pwBoundHolds(ret->exp, pwSig->rettype, carried);
                pwHiddenLeaves(ret->exp, carried, pwSig->rettype, LoanEscapeReturn);
                // On a GPU target, each return hands back one place
                // (flowloan.h, "GPU targets")
                uint32_t la, lb;
                if (pathGpuChoices && pwCarries(pwSig->rettype)) {
                    if (!pwRetSeen) {
                        pwRetFirst = carried;
                        pwRetSeen = 1;
                    }
                    else if (loanNearApart(pwRetFirst, carried, &la, &lb))
                        loanChosen(ret->exp, la, lb);
                }
            }
            pwReturnReleases(tempmark, carried);
            pwParmSelfDeaths();
            pwHandedBack(*nodesp);
            pwExit(*nodesp, 0);
            pwScopeEnd(0);
            dead = 1;
            break;
        }
        case BlockRetTag:
        {
            BreakRetNode *ret = (BreakRetNode *)*nodesp;
            if (ret->exp->tag != NilLitTag) {
                int loop = blk->flags & FlagLoop;
                if (blk->flags & FlagTailSemi)
                    pwDiscards(ret->exp);
                value = pwValue(&ret->exp, move && !loop);
                // A last line ending in ';' is dropped, whatever it carries
                if (loop || (blk->flags & FlagTailSemi) || frames[nframes - 1].dropped)
                    value = NULL;
            }
            if (!dead) {
                pwTempsEnd(tempmark, value);
                pwExit(*nodesp, frames[nframes - 1].declstart);
            }
            break;
        }
        default:
            if (isExpNode(*nodesp)) {
                pwDiscards(*nodesp);
                pwValue(nodesp, 0);
            }
            break;
        }
        if (dead)
            ntemps = tempmark;
        else if (!keeptemps || cnt == 1)
            pwTempsEnd(tempmark, NULL);
        // A lock's guard may give its lock back here
        if (pwSawGuard && !dead && !pwQuiet && !keeptemps && (*nodesp)->tag != BlockRetTag
            && (*nodesp)->tag != DropFlagTag)
            pwLockPoint(blk, *nodesp, 0);
    }
    return value;
}

static PathFrame *pwFramePush(BlockNode *blk) {
    if (nframes == framecap)
        frames = (PathFrame *)pathGrow(frames, &framecap, sizeof(PathFrame));
    PathFrame *frame = &frames[nframes++];
    frame->blk = blk;
    frame->declstart = ndecls;
    frame->mark = nlog;
    frame->exits = NULL;
    frame->loops = NULL;
    frame->dropped = blk == pwDroppedTry;
    return frame;
}

// On a GPU target, the value of 'node' -- an 'if', or a block left by 'break'
// -- must point at one place on every path it arrives by (flowloan.h, "GPU
// targets")
static void pwGpuOneValue(INode *node, PathDelta *paths) {
    if (!pathGpuChoices || paths == NULL || !pwCarries(((IExpNode *)node)->vtype))
        return;
    // The paths are pushed, last first: the message names them as written
    uint32_t la, lb;
    for (PathDelta *path = paths->next; path; path = path->next) {
        if (loanNearApart(paths->value, path->value, &la, &lb)) {
            loanChosen(node, lb, la);
            return;
        }
    }
}

// The join of the paths that left a block by 'break', or fell out of its end
static PathSet *pwBlockExits(PathFrame *frame, PathSet *value, int fallthrough) {
    if (frame->exits == NULL)
        return value;
    PathDelta *paths = frame->exits;
    if (fallthrough)
        paths = pathDeltaPush(paths, pathDelta(frame->mark, value));
    pwGpuOneValue((INode *)frame->blk, paths);
    pathRollback(frame->mark);
    value = NULL;
    for (PathDelta *path = paths; path; path = path->next)
        value = pathSetUnion(value, path->value);
    pathJoin(paths, 0);
    dead = 0;
    return value;
}

// *********************
// A lock's guard gives its lock back at the last use of its borrow
//
// A borrow through a lock permission reads through a hidden local of the
// block, its guard, which holds the lock. The borrow is the only way to the
// value the lock guards, so once nothing holding it is used again the lock
// protects nothing, and goes back there: after the statement holding the
// borrow's last use on each path, or where a branch that never uses it
// begins. The guard's drop flag (VarSeamHeld, as a seam's gives one) says it
// has, for the scope's end that every path still reaches.
//
// The last use is found forward, as a frozen borrow's is. At each point a
// guard might give its lock back -- after each statement, and at the start of
// an arm of an 'if' -- every holder of a loan rooted at the guard is given a
// live mark for that point, which its next use fires (loanUse). A point
// whose mark is never fired is one no use of the borrow follows on any path:
// the walk's end makes it a release (pwLockApply). The marks live in the
// holders' facts, so they join where paths do and go round a loop until it
// settles, and a holder's death or reassignment drops them.
// *********************

static void pwLockPoint(BlockNode *blk, INode *site, int kind) {
    for (uint32_t k = ndecls; k > 0; --k) {
        uint32_t gi = decls[k - 1];
        PathVar *gv = &pathVars[gi];
        if (gv->initing || gv->temp || gv->var->namesym != tempLocalName || !pwIsGuard(gv->var))
            continue;
        // A borrow carried by a value still being made, or by the stand-in of
        // a temporary some enclosing statement made, is used after this point
        // without a name to fire a mark: the lock stays
        int carried = loanFlightRootedAt(gi);
        for (uint32_t t = 0; t < ntemps && !carried; ++t) {
            if (!(temps[t] & PwTempDying))
                carried = loanSetRootedAt(pathVars[temps[t]].holds, gi);
        }
        if (carried)
            continue;
        uint32_t mark = 0;
        for (uint32_t pass = 0; pass < 2; ++pass) {
            uint32_t n = pass == 0 ? 0 : ndecls;
            INode **nodesp = NULL;
            uint32_t cnt = 0;
            if (pass == 0 && !pathDrops && pwParms)
                nodesp = nodesNodes(pwParms), cnt = pwParms->used;
            for (uint32_t i = 0; pass == 0 ? i < cnt : i < n; ++i) {
                uint32_t h = pass == 0 ? pathVar((VarDclNode *)nodesp[i]) : decls[i];
                PathVar *hv = &pathVars[h];
                if (!hv->holder || hv->temp || h == gi || !loanSetRootedAt(hv->holds, gi))
                    continue;
                if (mark == 0)
                    mark = loanLockLive(site, kind, gi);
                if (!pathSetHas(hv->pending, mark) && !loanLockStillLive(mark))
                    pathSetFacts(h, hv->holds, pathSetAdd(hv->pending, mark));
            }
        }
        if (mark == 0)
            continue;
        uint32_t i;
        for (i = 0; i < nlockpts; ++i) {
            if (lockpts[i].mark == mark)
                break;
        }
        if (i < nlockpts)
            continue;
        if (nlockpts == lockptcap)
            lockpts = (LockPoint *)pathGrow(lockpts, &lockptcap, sizeof(LockPoint));
        lockpts[nlockpts].blk = blk;
        lockpts[nlockpts].site = site;
        lockpts[nlockpts].guard = gv->var;
        lockpts[nlockpts].mark = mark;
        lockpts[nlockpts].start = (uint8_t)kind;
        ++nlockpts;
    }
}

// Where a point stands among its block's statements: the index of the
// statement it follows, or -1 for the start of the block, or -2 for neither
static int pwLockPos(LockPoint *pt) {
    if (pt->start)
        return -1;
    Nodes *stmts = pt->blk->stmts;
    for (uint32_t i = 0; i < stmts->used; ++i) {
        if (nodesGet(stmts, i) == pt->site)
            return (int)i;
    }
    return -2;
}

// The points never fired become statements giving the lock back. In one block
// the first of a guard's covers the rest after it, which every path reaches
// through it
static void pwLockApply() {
    for (uint32_t i = 0; i < nlockpts; ++i) {
        LockPoint *pt = &lockpts[i];
        if (loanLockStillLive(pt->mark))
            continue;
        int pos = pwLockPos(pt);
        if (pos == -2)
            continue;
        int covered = 0;
        for (uint32_t j = 0; j < nlockpts && !covered; ++j) {
            LockPoint *other = &lockpts[j];
            if (j == i || other->blk != pt->blk || other->guard != pt->guard || loanLockStillLive(other->mark))
                continue;
            int opos = pwLockPos(other);
            covered = opos < pos || (opos == pos && j < i);
        }
        if (covered)
            continue;
        // An earlier walk of this function left it already
        Nodes *stmts = pt->blk->stmts;
        INode *next = (uint32_t)(pos + 1) < stmts->used ? nodesGet(stmts, pos + 1) : NULL;
        if (next && next->tag == DropFlagTag && (next->flags & FlagLockGive) && ((DropFlagNode *)next)->var == pt->guard)
            continue;
        nodesInsert(&pt->blk->stmts, flowLockGive(pt->guard, pt->site), (size_t)(pos + 1));
        pt->guard->flowtempflags |= VarSeamHeld;
    }
}
static PathSet *pwBlock(BlockNode *blk, int fnblock, int move) {
    uint32_t f = nframes;
    int arm = pwArm;
    pwArm = 0;
    // A parallel each's statements are an outlined function's, an operator's
    // rewrite's one statement: neither gives a lock back in the middle
    int quiet = (blk->flags & (FlagParallel | FlagKeepTemps)) != 0;
    pwFramePush(blk);
    if (fnblock && pathDrops) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(pwParms, cnt, nodesp)) {
            uint32_t index = pathVar((VarDclNode *)*nodesp);
            if (ndecls == declcap)
                decls = (uint32_t *)pathGrow(decls, &declcap, sizeof(uint32_t));
            decls[ndecls++] = index;
            if (pathVars[index].tracked)
                pathSetState(index, DropWhole);
        }
    }
    pwQuiet += quiet;
    // An arm of an 'if' that uses a borrow no more than the 'if' before it did
    // gives its lock back as it begins
    if (arm && pwSawGuard && !pwQuiet && !fnblock)
        pwLockPoint(blk, (INode *)blk, 1);
    PathSet *value = pwStmts(blk, move);
    pwQuiet -= quiet;
    // A refused loop ended the walk: what is left of the state is not the block's
    if (pwRefused) {
        ndecls = frames[f].declstart;
        --nframes;
        dead = 1;
        return NULL;
    }
    // A match guard's binding, whose arm reads the same value again as the same variant
    // without testing it: what the guard did to that variant is met by the arm's use of it
    if (!dead && !fnblock) {
        for (uint32_t i = ndecls; i > frames[f].declstart; --i) {
            PathVar *gv = &pathVars[decls[i - 1]];
            if (gv->guardlive) {
                gv->guardlive = 0;
                loanUse(decls[i - 1], (INode *)gv->var);
            }
        }
    }
    if (!dead && !fnblock)
        pwScopeEndHanding(frames[f].declstart, value);
    int fallthrough = !dead;
    value = pwBlockExits(&frames[f], value, fallthrough);
    ndecls = frames[f].declstart;
    --nframes;
    return value;
}

// A loop: its body walked from the state at its head, then again from the
// join of that state with every path back to the head, until the head stops
// growing. Facts only grow and are drawn from a finite set, so it settles, or
// takes more than PathLoopCap walks and is refused (pwLoopRefuse); errors fire
// the first time they arise and are reported once. Only a 'break' leaves it.
static PathSet *pwLoop(BlockNode *blk) {
    uint32_t f = nframes;
    pwFramePush(blk);
    ++statLoops;
    uint32_t walks = 0;
    int quiet = (blk->flags & (FlagParallel | FlagKeepTemps)) != 0;
    while (1) {
        PathFrame *frame = &frames[f];
        frame->mark = nlog;
        frame->exits = NULL;
        frame->loops = NULL;
        ++walks;
        pwQuiet += quiet;
        pwStmts(blk, 0);
        pwQuiet -= quiet;
        frame = &frames[f];
        if (pwRefused) {
            // A loop inside this one was refused
            ndecls = frame->declstart;
            --nframes;
            dead = 1;
            return NULL;
        }
        if (!dead) {
            pwScopeEnd(frame->declstart);
            frame->loops = pathDeltaPush(frame->loops, pathDelta(frame->mark, NULL));
        }
        ndecls = frame->declstart;
        dead = 0;
        pathRollback(frame->mark);
        if (!pathJoin(frame->loops, 1))
            break;
        ++statRewalks;
        // A loop still changing at the cap is refused (pwLoopRefuse)
        if (walks >= PathLoopCap) {
            pwLoopRefuse(blk, walks);
            --nframes;
            dead = 1;
            return NULL;
        }
    }
    if (walks > statMostWalks)
        statMostWalks = walks;
    PathFrame *frame = &frames[f];
    PathSet *value = NULL;
    if (frame->exits) {
        pwGpuOneValue((INode *)blk, frame->exits);
        for (PathDelta *path = frame->exits; path; path = path->next)
            value = pathSetUnion(value, path->value);
        pathJoin(frame->exits, 0);
    }
    else
        dead = 1;
    --nframes;
    return value;
}

static int pwUsesVarFn(INode *node, void *ctx) {
    return isNameUseNode(node) && ((NameUseNode *)node)->dclnode == (INode *)ctx;
}

// A match case with a guard is walked as 'is T && {let x = [T]v; guard}' and then 'let x =
// [T]v' again in the arm, which does not test the variant a second time. So a guard that changes
// the variant through another name, which the arm's 'x' (a view into the variant) could not
// have been told of, is met by the arm's use of 'x': the guard's own binding, made from the
// same value as the same variant, is marked as used where the guard ends (pwBlock) when the
// arm uses its 'x'. A binding the arm does not use, or a guard that leaves the variant, is
// not touched by it
static void pwGuardArm(INode *cond, INode *arm) {
    if (cond->tag != AndLogicTag || !(cond->flags & FlagMatchGuard) || arm->tag != BlockTag)
        return;
    INode *gblk = ((LogicNode *)cond)->rexp;
    if (gblk == NULL || gblk->tag != BlockTag || ((BlockNode *)gblk)->stmts->used == 0)
        return;
    INode *first = nodesGet(((BlockNode *)gblk)->stmts, 0);
    if (first->tag != VarDclTag)
        return;
    VarDclNode *gvar = (VarDclNode *)first;
    Nodes *stmts = ((BlockNode *)arm)->stmts;
    for (uint32_t i = 0; i < stmts->used; ++i) {
        INode *stmt = nodesGet(stmts, i);
        if (stmt->tag != VarDclTag || ((VarDclNode *)stmt)->namesym != gvar->namesym)
            continue;
        for (uint32_t k = i + 1; k < stmts->used; ++k) {
            if (siVisit(nodesGet(stmts, k), pwUsesVarFn, stmt))
                pathVars[pathVar(gvar)].guardlive = 1;
        }
        return;
    }
}

// An 'if': each branch is a path from the state its conditions leave, and the
// paths join after it. A missing 'else' is a path that runs no branch.
static PathSet *pwIf(IfNode *ifnode, int move) {
    INode **nodesp;
    uint32_t cnt;
    uint32_t mark = 0;
    int first = 1;
    int haselse = 0;
    PathDelta *paths = NULL;
    PathSet *value = NULL;
    for (nodesFor(ifnode->condblk, cnt, nodesp)) {
        if (*nodesp == elseCond)
            haselse = 1;
        else {
            // What the condition makes dies once it is decided
            uint32_t tempmark = ntemps;
            if (cnt > 1)
                pwGuardArm(*nodesp, nodesp[1]);
            pwValue(nodesp, 0);
            pwTempsEnd(tempmark, NULL);
        }
        if (first) {
            // What the first condition did holds on every path
            mark = nlog;
            first = 0;
        }
        INode *cond = *nodesp;
        nodesp++; cnt--;
        uint32_t condmark = nlog;
        pwArm = 1;
        // A test whose arm knows the variant by it alone, though the path past it rests on
        // earlier tests too: in the arm, what those tests' loans met is left behind
        if (cond != elseCond && cond->tag == IsTag && (cond->flags & FlagNarrowArmAlone)
                && (cond->flags & FlagNarrowKeeps)) {
            VarDclNode *tested = pwNamedVar(((CastNode *)cond)->exp);
            if (tested)
                pwNarrowName(cond, tested, 0);
        }
        PathSet *armval = pwBlock((BlockNode *)*nodesp, 0, move);
        if (!dead) {
            paths = pathDeltaPush(paths, pathDelta(mark, armval));
            value = pathSetUnion(value, armval);
        }
        dead = 0;
        pathRollback(condmark);
    }
    if (haselse)
        pwGpuOneValue((INode *)ifnode, paths);
    else
        paths = pathDeltaPush(paths, pathDelta(mark, NULL));
    pathRollback(mark);
    if (paths == NULL)
        dead = 1;
    else
        pathJoin(paths, 0);
    return value;
}

// *********************
// A seam: 'await' in an actor's method, where the method returns to its
// actor's dispatcher to wait (flow.md, "A seam"). What the seam does, in its
// order: every borrow ends -- a scope ending, so a holder still holding one is
// refused only if it is used again, by the ordinary diagnostic at the seam,
// and a lock's guard gives its lock back with its borrow; the freezes those
// borrows held lift; what is used after the seam, and every droppable still
// holding its value, moves into the continuation's record; the rest is left.
// The record is not built yet: what each variable in scope would do is noted
// on the 'await' (AwaitNode.seamvars), which awaitReportUnbuilt reports.
// *********************

// Is this variable one of the function's parameters?
static int pwIsParm(VarDclNode *var) {
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(pwParms, cnt, nodesp)) {
        if (*nodesp == (INode *)var)
            return 1;
    }
    return 0;
}

// Note what a seam found of a variable, joining what an earlier walk of a
// loop's body found there
static void pwSeamNoteIn(SeamVar **seamvars, uint32_t *nseamvars, uint32_t *seamcap, VarDclNode *var, uint8_t flags) {
    for (uint32_t i = 0; i < *nseamvars; ++i) {
        if ((*seamvars)[i].var == var) {
            (*seamvars)[i].flags |= flags;
            return;
        }
    }
    if (*nseamvars == *seamcap)
        *seamvars = (SeamVar *)pathGrow(*seamvars, seamcap, sizeof(SeamVar));
    (*seamvars)[*nseamvars].var = var;
    (*seamvars)[*nseamvars].flags = flags;
    ++*nseamvars;
}

static void pwSeamNote(AwaitNode *node, VarDclNode *var, uint8_t flags) {
    pwSeamNoteIn(&node->seamvars, &node->nseamvars, &node->seamcap, var, flags);
}

static void pwYieldNote(YieldNode *node, VarDclNode *var, uint8_t flags) {
    pwSeamNoteIn(&node->seamvars, &node->nseamvars, &node->seamcap, var, flags);
}

void pathSeamLive(INode *seam, uint32_t var) {
    if (seam->tag == YieldTag)
        pwYieldNote((YieldNode *)seam, pathVars[var].var, SeamLive);
    else
        pwSeamNote((AwaitNode *)seam, pathVars[var].var, SeamLive);
}

// Is this variable a lock's guard: the owner a borrow through a lock
// permission reads through, holding its lock (borrowLockPlace)?
static int pwIsGuard(VarDclNode *var) {
    INode *type = var->vtype ? itypeGetTypeDcl(var->vtype) : NULL;
    return type && type->tag == RefTag && permHeldKind(((RefNode *)type)->perm);
}

// A loan set with only its global loans
static PathSet *pwGlobalOnly(PathSet *set) {
    if (set == NULL)
        return set;
    PathSet *kept = set;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if (!loanIsGlobal(loanOf(set->ids[i])))
            kept = pathSetWithout(kept, set->ids[i]);
    }
    return kept;
}

// What drop flags' state says a variable holds at a seam. A variable never
// given its value, or moved out, on every path here holds nothing to carry
// (the state is followed for a variable that moves or has something to do as it
// dies; any other holds its value), and one whose initializer holds the seam
// holds nothing yet. An owner hollowed here is released without what moved.
// A walk not following drop states, made after the one that did for its loans'
// verdicts alone (fnDclTypeCheck), knows none of this and says nothing: a
// seam's notes are joined across walks, so what the first noted stands
static uint8_t pwSeamHolds(PathVar *pv) {
    if (!pathDrops)
        return 0;
    uint8_t flags = 0;
    if (!pv->initing && (!pv->tracked || (pv->state & (DropWhole | DropHollow))))
        flags |= SeamOpen;
    if (pv->tracked && (pv->state & DropHollow))
        flags |= SeamHollow;
    return flags;
}

// One variable in scope at a seam. The actor's 'self' is lent afresh by the
// dispatcher to what follows the seam, as the call that resumes the method
// carries it, so its own borrow does not end and it is not in the record;
// what was borrowed through it does end.
static void pwSeamVar(AwaitNode *node, uint32_t index, int isparm) {
    PathVar *pv = &pathVars[index];
    VarDclNode *var = pv->var;
    uint8_t flags = (isparm ? SeamParm : 0) | (pv->temp ? SeamTemp : 0);
    if (isparm && var->namesym == selfName) {
        pwSeamNote(node, var, flags | SeamOpen);
        return;
    }
    flags |= pwSeamHolds(pv);
    if (var->vtype && !flowNoDeath(var->vtype) && itypeNeedsFinal(var->vtype))
        flags |= SeamDies;
    if (pwIsGuard(var))
        flags |= SeamGuard;
    // The borrow an operator's rewrite keeps in a temporary that is no holder
    // (pwVarDcl): only '<-' given a list of entries, one holding the seam,
    // still holds it there, its receiver borrowed once for all of them. A
    // compound assignment makes an operand holding a seam before it borrows
    // (fnCallOpAssgn)
    if (var->namesym == tempName && (flags & SeamOpen) && !pv->holder && var->vtype
        && pwIsBorrowed(itypeGetTypeDcl(var->vtype)) && node->seamno != UINT32_MAX) {
        node->seamno = UINT32_MAX;
        errorMsgNode((INode *)node, ErrorUnbuiltAwait,
            "'await' is not built here yet, so nothing is generated for it: it stands among the entries a '<-' appends, whose receiver is borrowed once for all of them and would be held across the seam. Append the awaited value with a '<-' of its own.");
    }
    // Every borrow that is not global ends: a pending conflict, fired by the
    // holder's next use, and the loans gone from what it holds, so what they
    // froze is free from here on
    if (pv->holder) {
        uint32_t ended = loanSeamEnds(pv->holds);
        if (ended) {
            flags |= SeamEnds;
            pathSetFacts(index, pwGlobalOnly(pv->holds),
                pathSetAdd(pv->pending, loanSeamPending((INode *)node, ended, index)));
        }
    }
    // Whether it is used after the seam: its next use, on any path, fires
    // this mark; a store over it whole, or its scope's end, drops it
    if (!pv->temp)
        pathSetFacts(index, pv->holds, pathSetAdd(pv->pending, loanSeamLive((INode *)node, index)));
    pwSeamNote(node, var, flags);
}

static void pwGenSeam(INode *seam);

static PathSet *pwSeam(AwaitNode *node, int move) {
    // What is awaited runs before the seam, and the 'await' takes its value
    PathSet *carried = pwValue(&node->exp, 1);
    node->walked = 1;
    // What a call or a value around the seam already carries is used after it
    uint32_t flight = loanFlightMark();
    if (move)
        loanFlightPush(carried, 0);
    loanSeamFlight((INode *)node);
    loanFlightPop(flight);
    // Each variable in scope, in the order declared: the parameters, which a
    // walk for drop flags has put on the stack of declarations already, the
    // locals, and the temporaries of the statements being walked
    // In an async generator the seam is the generator's, whose frame keeps
    // what lives across it, as at a 'yield'
    GenInfo *asyncgen = pwCurFn && yieldAny() ? yieldGenOf(pwCurFn) : NULL;
    if (asyncgen && asyncgen->isasync)
        pwGenSeam((INode *)node);
    else {
        if (!pathDrops) {
            INode **nodesp;
            uint32_t cnt;
            for (nodesFor(pwParms, cnt, nodesp))
                pwSeamVar(node, pathVar((VarDclNode *)*nodesp), 1);
        }
        for (uint32_t i = 0; i < ndecls; ++i)
            pwSeamVar(node, decls[i], pwIsParm(pathVars[decls[i]].var));
        for (uint32_t i = 0; i < ntemps; ++i) {
            if (!(temps[i] & PwTempDying))
                pwSeamVar(node, temps[i], 0);
        }
    }
    // A step of an async generator is taken again once the wait ends: the
    // generator is borrowed again after the seam, so it lives across it and
    // may hold no borrow the seam ends
    if (node->step && node->exp->tag == FnCallTag)
        pwValue(&nodesGet(((FnCallNode *)node->exp)->args, 0), 0);
    // The value waited for arrives after the seam: a borrow it would carry
    // ended there
    return pwGlobalOnly(carried);
}

// A loan set without the loans of the generator's own ground
static PathSet *pwGenKept(PathSet *set) {
    if (set == NULL)
        return set;
    PathSet *kept = set;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if (loanIsGenOwn(loanOf(set->ids[i])))
            kept = pathSetWithout(kept, set->ids[i]);
    }
    return kept;
}

// The variable the writer named that holds a borrow through the lock taken in
// the hidden temporary 'guard' (a parameter or a local, not itself hidden), or
// NULL where the borrow has no name of its own
static VarDclNode *pwGuardHolder(uint32_t guard) {
    if (!pathDrops && pwParms) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(pwParms, cnt, nodesp)) {
            PathVar *hv = &pathVars[pathVar((VarDclNode *)*nodesp)];
            if (hv->holder && !hv->temp && hv->var->namesym != tempLocalName && hv->var->namesym != tempName
                && loanSetRootedAt(hv->holds, guard))
                return hv->var;
        }
    }
    for (uint32_t i = 0; i < ndecls; ++i) {
        PathVar *hv = &pathVars[decls[i]];
        if (decls[i] != guard && hv->holder && !hv->temp && hv->var->namesym != tempLocalName
            && hv->var->namesym != tempName && loanSetRootedAt(hv->holds, guard))
            return hv->var;
    }
    return NULL;
}

// The generator's seams the walk has reached, each once, judged when it ends
// (pwGenFrameJudge)
static INode **pwGenSeams = NULL;
static uint32_t npwGenSeams = 0;
static uint32_t pwGenSeamCap = 0;

// What the generator's frame would keep may not hold a traced reference: the
// collector finds one on the stack, not in the generator's value. Asked when the
// walk has ended, of the variables genlGenPlan puts in the frame: that a
// variable is used after a seam (SeamLive) is only known at that use
// (pathSeamLive), so the seam itself cannot ask
static void pwGenFrameJudge(void) {
    for (uint32_t s = 0; s < npwGenSeams; ++s) {
        INode *node = pwGenSeams[s];
        uint32_t nseamvars;
        SeamVar *seamvars = yieldSeamVars(node, &nseamvars);
        for (uint32_t i = 0; i < nseamvars; ++i) {
            SeamVar *sv = &seamvars[i];
            // A lock's guard is refused at the seam itself (pwYieldVar)
            if (sv->flags & (SeamTemp | SeamGuard | SeamParm))
                continue;
            if (!(sv->flags & SeamOpen) || !(sv->flags & (SeamLive | SeamDies)))
                continue;
            if (sv->var->vtype && itypeHoldsTraced(sv->var->vtype))
                errorMsgNode(node, ErrorGenFrame,
                    "'%s' holds a traced reference, which this generator's frame cannot keep across a '%s': the collector finds a traced reference on the stack, and a frame lives in the generator's value. Keep it in a variable of the caller's, or yield what it points to.",
                    &sv->var->namesym->namestr, node->tag == AwaitTag ? "await" : "yield");
        }
    }
}

// One variable in scope at a generator's seam. What it does there is noted on
// the 'yield': whether it holds its value, is used after the seam, does
// something as it dies, or holds a borrow of the generator's own ground, which
// ends there (the 'await''s rule, with 'global' meaning the ground the
// generator does not own: pwSeamVar)
static void pwGenNote(INode *seam, VarDclNode *var, uint8_t flags) {
    if (seam->tag == AwaitTag)
        pwSeamNote((AwaitNode *)seam, var, flags);
    else
        pwYieldNote((YieldNode *)seam, var, flags);
}

static void pwYieldVar(INode *node, uint32_t index, int isparm) {
    PathVar *pv = &pathVars[index];
    VarDclNode *var = pv->var;
    uint8_t flags = (isparm ? SeamParm : 0) | (pv->temp ? SeamTemp : 0);
    // The generator is the 'self' a call of its 'next' lends: it stays where it
    // is across the seam, and holds the parameters
    if (isparm && var->namesym == selfName) {
        pwGenNote(node, var, flags | SeamOpen);
        return;
    }
    flags |= pwSeamHolds(pv);
    if (var->vtype && !flowNoDeath(var->vtype) && itypeNeedsFinal(var->vtype))
        flags |= SeamDies;
    if (pwIsGuard(var)) {
        flags |= SeamGuard;
        // Its holder may have ended at an earlier seam: keep the first name
        if (var->namesym == tempLocalName && !pv->guardname)
            pv->guardname = pwGuardHolder(index);
    }
    if (pv->holder) {
        uint32_t ended = loanGenOwnIn(pv->holds);
        if (ended) {
            flags |= SeamEnds;
            pathSetFacts(index, pwGenKept(pv->holds),
                pathSetAdd(pv->pending, node->tag == AwaitTag ? loanSeamPending(node, ended, index)
                    : loanYieldPending(node, ended, index)));
        }
    }
    if (!pv->temp)
        pathSetFacts(index, pv->holds, pathSetAdd(pv->pending, loanSeamLive(node, index)));
    // What the generator's frame keeps it holds in its own storage, so not a lock
    // taken: its borrow would have to last across the seam. A guard's death
    // gives the lock back, so it is judged here; a traced reference, which the
    // frame cannot keep either, waits for the walk's end (pwGenFrameJudge).
    // Reported once at the seam, however many times a loop's body is walked
    if ((flags & SeamOpen) && (flags & SeamDies) && !(flags & SeamTemp) && (flags & SeamGuard)) {
        int seen = 0;
        uint32_t nseamvars;
        SeamVar *seamvars = yieldSeamVars(node, &nseamvars);
        for (uint32_t i = 0; i < nseamvars; ++i)
            seen |= seamvars[i].var == var;
        if (!seen) {
            // A lock's guard is a hidden temporary, which the writer never
            // named: say the variable that holds a borrow through it, else
            // where the lock was taken
            VarDclNode *holder = var->namesym == tempLocalName ? pv->guardname : NULL;
            char who[200];
            if (holder)
                snprintf(who, sizeof(who), "'%s' holds a lock", &holder->namesym->namestr);
            else if (var->namesym == tempLocalName)
                snprintf(who, sizeof(who), "The lock taken at %u:%u is held", var->linenbr,
                    (uint32_t)(var->srcp - var->linep) + 1);
            else
                snprintf(who, sizeof(who), "'%s' holds a lock", &var->namesym->namestr);
            errorMsgNode(node, ErrorGenFrame,
                "%s, and the lock would stay held across this '%s', while the generator waits to be resumed. Let the guard end before it, or take the lock again after.",
                who, node->tag == AwaitTag ? "await" : "yield");
        }
    }
    pwGenNote(node, var, flags);
}

// A seam of a generator, a 'yield' or an async one's 'await': noted to be
// judged at the walk's end, and each variable in scope noted on it
static void pwGenSeam(INode *seam) {
    int walked = seam->tag == AwaitTag ? 0 : ((YieldNode *)seam)->walked;
    for (uint32_t s = 0; s < npwGenSeams && !walked; ++s)
        walked = pwGenSeams[s] == seam;
    if (!walked) {
        if (npwGenSeams == pwGenSeamCap)
            pwGenSeams = (INode **)pathGrow(pwGenSeams, &pwGenSeamCap, sizeof(INode *));
        pwGenSeams[npwGenSeams++] = seam;
    }
    // The caller may drop the generator here, and read what the body stored
    // through a parameter
    pwHandedBack(seam);
    // The statement's own temporaries end with it, before the seam
    if (!pathDrops) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(pwParms, cnt, nodesp))
            pwYieldVar(seam, pathVar((VarDclNode *)*nodesp), 1);
    }
    for (uint32_t i = 0; i < ndecls; ++i)
        pwYieldVar(seam, decls[i], pwIsParm(pathVars[decls[i]].var));
}

// The caller of a generator, as the loan walk sees it: a variable that holds
// every borrow a 'yield' has handed out on the paths reaching a point, and that
// nothing ends, since the caller may keep the value for as long as the
// generator lives (loanYieldHolder)
static VarDclNode *pwYieldCallerDcl = NULL;

static uint32_t pwYieldCaller(INode *exp) {
    if (pwYieldCallerDcl == NULL) {
        pwYieldCallerDcl = newVarDclFull(tempName, VarDclTag, ((IExpNode *)exp)->vtype, (INode *)immPerm, NULL);
        inodeLexCopy((INode *)pwYieldCallerDcl, exp);
        pwYieldCallerDcl->scope = 2;
        pwYieldCallerDcl->flowtracked = 1;
    }
    return pathVar(pwYieldCallerDcl);
}

// A generator's seam, 'yield': the result 'next' gives is made, and the body is
// left there to be resumed. What it hands the caller carries no borrow of the
// generator's own ground, as a 'return''s carries none of the function's, and
// the caller then holds it for the rest of the body (pwYieldCaller): a change
// the body makes afterwards to what it borrows is refused as if a local held it.
// Then each variable in scope is noted (pwYieldVar)
static PathSet *pwYield(YieldNode *node) {
    PathSet *carried = pwValue(&node->exp, 1);
    uint32_t own = loanGenOwnIn(carried);
    if (own)
        loanEscape(node->exp, own, LoanEscapeReturn);
    else
        pwBoundHolds(node->exp, pwSig->rettype, carried);
    pwHiddenLeaves(node->exp, carried, ((IExpNode *)node->exp)->vtype, LoanEscapeReturn);
    // A borrow of the generator's own ground is refused above, not held
    if (pathLoans && carried) {
        uint32_t caller = pwYieldCaller(node->exp);
        loanYieldHolder(caller);
        pathSetFacts(caller, pathSetUnion(pathVars[caller].holds, pwGenKept(carried)), pathVars[caller].pending);
    }
    pwGenSeam((INode *)node);
    node->walked = 1;
    // In a two-way generator the call that resumes brings 'next''s parameter
    // again, whatever the body did with the last one
    GenInfo *gen = pwCurFn ? yieldGenOf(pwCurFn) : NULL;
    if (gen && gen->twoway && pwParms->used > 1) {
        uint32_t in = pathVar((VarDclNode *)nodesGet(pwParms, 1));
        if (pathVars[in].tracked)
            pathSetState(in, DropWhole);
    }
    return NULL;
}

// Walk an expression as a value, returning the loans it may carry. 'move'
// says the value goes to a new holder, which moves it when its type moves.
static PathSet *pwValue(INode **nodep, int move) {
    if (pwRefused)
        return NULL;
    INode *node = *nodep;
    // A raw pointer met as a value: a borrow made from one has no loan the walk
    // could follow, so what the body does with a parameter is not fully seen
    // (pwTieWarn)
    if (isExpNode(node) && ((IExpNode *)node)->vtype && iexpGetTypeDcl(node)->tag == PtrTag)
        pwTieBlind = 1;
    // An element borrowed where it lies, '&mut ls[i]': a borrow of that element of the array's place
    if (pwIsElemBorrow(node)) {
        Place pl;
        PathSet *base;
        INode *perm;
        INode *site;
        if (!pwElemBorrowPlace(node, &pl, &base, &perm, &site))
            return pwElemBorrowAfter(node, NULL, base);
        return pwElemBorrowAfter(node, &pl, pwLend(site, &pl, perm, loanBorrowAccess(perm), NULL));
    }
    if (pwNamedVar(node) || node->tag == DerefTag || node->tag == ArrIndexTag
        || node->tag == FldAccessTag)
        return pwPlaceValue(nodep, move);
    if (isNameUseNode(node))
        return NULL;
    switch (node->tag) {
    case BlockTag:
        return (node->flags & FlagLoop) ? pwLoop((BlockNode *)node) : pwBlock((BlockNode *)node, 0, move);
    case IfTag:
        return pwIf((IfNode *)node, move);
    case AssignTag:
        return pwAssign((AssignNode *)node);
    case FnCallTag:
        return pwCall((FnCallNode *)node);
    case BorrowTag:
    case ArrayBorrowTag:
        return pwBorrow(node, 0);
    case AllocateTag:
    {
        PathSet *holds = pathSetUntagged(pwValue(&((RefNode *)node)->vtexp, 1));
        pwShapeReleased(node, ((IExpNode *)node)->vtype, PwHookAlloc, NULL);
        return holds;
    }
    case VTupleTag:
    case TypeLitTag:
    {
        // Each element's loans are in flight until the value is built. In a
        // struct declaring lifetimes, each field's are held in its slot,
        // where it holds one (flowloan.h); elsewhere a value's tags are not
        // of the type it is part of.
        PathSet *holds = NULL;
        uint32_t mark = loanFlightMark();
        Nodes *elems = node->tag == VTupleTag ? ((TupleNode *)node)->elems : ((FnCallNode *)node)->args;
        StructNode *slotted = node->tag == TypeLitTag ? lifeSlotted(((IExpNode *)node)->vtype) : NULL;
        StructNode *tpslotted = node->tag == TypeLitTag && !slotted ? lifeTpSlotted(((IExpNode *)node)->vtype) : NULL;
        StructNode *litstruct = node->tag == TypeLitTag ? (StructNode *)itypeGetTypeDcl(((IExpNode *)node)->vtype) : NULL;
        if (litstruct && litstruct->tag != StructTag)
            litstruct = NULL;
        uint32_t localorder[8];
        uint32_t *order = pwOrder(elems, localorder);
        uint32_t nelems = elems ? elems->used : 0;
        // A variant's instance holds its tag field ahead of the fields the literal gives
        uint32_t tpoff = tpslotted && litstruct && litstruct != tpslotted && litstruct->fields.used > nelems
            ? litstruct->fields.used - nelems : 0;
        // The parts, to be asked where borrows meet in one value (pwJoinStores)
        INode *localparts[8];
        PathSet *localsets[8];
        int inarena = node == pwArenaValue;
        int join = pathLoans && !slotted && nelems >= 2 && !inarena;
        INode **joinparts = !join ? NULL : nelems <= 8 ? localparts : (INode **)memAllocBlk(nelems * sizeof(INode *));
        PathSet **joinsets = !join ? NULL : nelems <= 8 ? localsets : (PathSet **)memAllocBlk(nelems * sizeof(PathSet *));
        // Where each part is held while the parts after it are walked
        uint32_t localflight[8];
        uint32_t *flight = nelems <= 8 ? localflight : (uint32_t *)memAllocBlk(nelems * sizeof(uint32_t));
        for (uint32_t k = 0; k < nelems; ++k) {
            uint32_t fieldi = order[k];
            INode **nodesp = &nodesGet(elems, fieldi);
            INode **valp = (*nodesp)->tag == NamedValTag ? &((NamedValNode *)*nodesp)->val : nodesp;
            INode *savedvalue = pwArenaValue;
            pwArenaValue = inarena ? *valp : NULL;
            PathSet *carried = pwValue(valp, node->tag == TypeLitTag || move);
            pwArenaValue = savedvalue;
            // A field holding only ''static' borrows is given only a global's
            if (litstruct && fieldi < litstruct->fields.used) {
                FieldDclNode *field = (FieldDclNode *)nodelistGet(&litstruct->fields, fieldi);
                carried = pwStaticOnly(*valp, field->vtype, litstruct->namesym, field->namesym, carried);
            }
            if (join) {
                joinparts[fieldi] = *valp;
                joinsets[fieldi] = carried;
            }
            flight[fieldi] = loanFlightPushOf(carried, 0, *valp);
            uint32_t tag = 0;
            if (tpslotted && litstruct && fieldi + tpoff < litstruct->fields.used)
                tag = lifeTpFieldTag(litstruct, (FieldDclNode *)nodelistGet(&litstruct->fields, fieldi + tpoff));
            else if (slotted && fieldi < slotted->fields.used)
                tag = lifeFieldTag(slotted, (FieldDclNode *)nodelistGet(&slotted->fields, fieldi));
            carried = tag ? pathSetRemake(carried, RemakeTagged, tag, 0) : pathSetUntagged(carried);
            // A closure's capture its '()' lends nothing of
            if (litstruct && fieldi < litstruct->fields.used) {
                uint8_t blind = ((FieldDclNode *)nodelistGet(&litstruct->fields, fieldi))->capblind;
                if (blind)
                    carried = pathSetRemake(carried, RemakeBlind, 0, blind);
            }
            holds = pathSetUnion(holds, carried);
        }
        // What a part was given by a store a later one made (pwLentGains)
        for (uint32_t fieldi = 0; fieldi < nelems; ++fieldi) {
            PathSet *gain = loanFlightGained(flight[fieldi]);
            if (gain == NULL)
                continue;
            if (join)
                joinsets[fieldi] = pathSetUnion(joinsets[fieldi], gain);
            uint32_t tag = 0;
            if (tpslotted && litstruct && fieldi + tpoff < litstruct->fields.used)
                tag = lifeTpFieldTag(litstruct, (FieldDclNode *)nodelistGet(&litstruct->fields, fieldi + tpoff));
            else if (slotted && fieldi < slotted->fields.used)
                tag = lifeFieldTag(slotted, (FieldDclNode *)nodelistGet(&slotted->fields, fieldi));
            holds = pathSetUnion(holds, tag ? pathSetRemake(gain, RemakeTagged, tag, 0) : pathSetUntagged(gain));
        }
        loanFlightPop(mark);
        if (join)
            pwJoinStores(node, joinparts, joinsets, nelems);
        return holds;
    }
    case ArrayLitTag:
    {
        PathSet *holds = NULL;
        uint32_t mark = loanFlightMark();
        Nodes *elems = ((ArrayNode *)node)->elems;
        uint32_t localorder[8];
        uint32_t *order = pwOrder(elems, localorder);
        uint32_t nelems = elems ? elems->used : 0;
        INode *localparts[8];
        PathSet *localsets[8];
        int inarena = node == pwArenaValue;
        int join = pathLoans && nelems >= 2 && !inarena;
        INode **joinparts = !join ? NULL : nelems <= 8 ? localparts : (INode **)memAllocBlk(nelems * sizeof(INode *));
        PathSet **joinsets = !join ? NULL : nelems <= 8 ? localsets : (PathSet **)memAllocBlk(nelems * sizeof(PathSet *));
        uint32_t localflight[8];
        uint32_t *flight = nelems <= 8 ? localflight : (uint32_t *)memAllocBlk(nelems * sizeof(uint32_t));
        for (uint32_t k = 0; k < nelems; ++k) {
            INode **nodesp = &nodesGet(elems, order[k]);
            INode *savedvalue = pwArenaValue;
            pwArenaValue = inarena ? *nodesp : NULL;
            PathSet *carried = pwValue(nodesp, 1);
            pwArenaValue = savedvalue;
            if (join) {
                joinparts[order[k]] = *nodesp;
                joinsets[order[k]] = carried;
            }
            flight[order[k]] = loanFlightPushOf(carried, 0, *nodesp);
            holds = pathSetUnion(holds, pathSetUntagged(carried));
        }
        for (uint32_t i = 0; i < nelems; ++i) {
            PathSet *gain = loanFlightGained(flight[i]);
            if (gain == NULL)
                continue;
            if (join)
                joinsets[i] = pathSetUnion(joinsets[i], gain);
            holds = pathSetUnion(holds, pathSetUntagged(gain));
        }
        loanFlightPop(mark);
        if (join)
            pwJoinStores(node, joinparts, joinsets, nelems);
        return holds;
    }
    case CastTag:
    {
        // A borrow made a raw pointer, or one made from a raw pointer, is a
        // route the walk does not follow: what the body does with a parameter
        // is not fully seen (pwTieWarn)
        if (iexpGetTypeDcl(node)->tag == PtrTag || iexpGetTypeDcl(((CastNode *)node)->exp)->tag == PtrTag)
            pwTieBlind = 1;
        if (pathLoans && castSumNarrows(node)) {
            pwNarrowCopy(node);
            if (!(node->flags & FlagNarrowOwnBorrow))
                return pwNarrowShared((CastNode *)node, 0);
            uint32_t alias = pwNarrowAliased((CastNode *)node);
            if (alias)
                return pwNarrowShared((CastNode *)node, alias);
        }
        if (!(node->flags & FlagConvert) && pwIsOwnedLent((CastNode *)node))
            return pwOwnedLent((CastNode *)node);
        // A conversion moves nothing but an owner it carries; whatever borrow
        // its value holds came from its operand ('case let Some(e)' converts
        // the matched 'Option[&T]' to its 'Some[&T]'), of no struct's slot
        PathSet *holds = pwValue(&((CastNode *)node)->exp, flowCastCarries(node) ? move : 0);
        // A reference narrowed into a variant and not followed above (a 'uni' one, or a
        // match's own '&' with no 'mut' borrow held): where what it is narrowed from is a
        // reference nothing else reaches, that may be given another name while it is used
        INode *sum = pathLoans ? castNarrowedSum(node) : NULL;
        if (sum)
            loanShapeRefViews(holds, sum);
        // One into an owning virtual reference ('Uni[Trait]' from a 'Uni[H]')
        // keeps its operand's value under a type that names no lifetime, so
        // nothing after follows what it holds: it may hold only global
        // borrows, Rust's 'Box<dyn Trait>' being 'dyn Trait + 'static'
        // (lifetime.h, "Lifetime bounds")
        if (pathLoans && (node->flags & FlagConvert) && flowCastCarries(node)) {
            uint32_t loan = loanNotStaticIn(pwSig, holds);
            if (loan)
                loanNotBoxable(node, loan);
        }
        // A downcast: what the value reaches no signature of the trait object names
        if (pathLoans && iexpGetTypeDcl(node)->tag == RefTag
                && iexpGetTypeDcl(((CastNode *)node)->exp)->tag == VirtRefTag) {
            INode *trait = itypeGetTypeDcl(((RefNode *)iexpGetTypeDcl(((CastNode *)node)->exp))->vtexp);
            if (trait->tag == StructTag)
                holds = pwNarrowSet(holds, holds, trait);
        }
        // A borrow made a raw pointer holds no loan of what it pointed at (pwPointerOf)
        if (iexpGetTypeDcl(node)->tag == PtrTag && pwIsBorrowed(iexpGetTypeDcl(((CastNode *)node)->exp)))
            holds = pwPointerOf(holds);
        // What a name narrowed to a variant reads out of the enum holds only what its own
        // type does: a variant of only ''static' borrows takes a global's loans alone
        if (pathLoans) {
            INode *from = iexpGetTypeDcl(((CastNode *)node)->exp);
            INode *to = iexpGetTypeDcl(node);
            if (from->tag == StructTag && to->tag == StructTag && from != to
                    && (((StructNode *)from)->flags & TraitType))
                holds = pwGlobalRead(((IExpNode *)node)->vtype, holds);
        }
        if (!pwCarries(((IExpNode *)node)->vtype))
            return NULL;
        // An enum made one of its own variants holds the slots of the same type parameters
        // (row 1410): its loans keep their tags; any other conversion is of no struct's slot
        if (pathLoans) {
            StructNode *tproot = lifeTpSlotted(((IExpNode *)node)->vtype);
            if (tproot && tproot == lifeTpSlotted(((IExpNode *)((CastNode *)node)->exp)->vtype))
                return holds;
        }
        return pathSetUntagged(holds);
    }
    case IsTag:
        pwValue(&((CastNode *)node)->exp, 0);
        if (node->flags & FlagNarrowTest) {
            VarDclNode *tested = pwNamedVar(((CastNode *)node)->exp);
            if (tested)
                pwNarrowName(node, tested, (node->flags & FlagNarrowKeeps) != 0);
        }
        return NULL;
    case NotLogicTag:
        pwValue(&((LogicNode *)node)->lexp, 0);
        return NULL;
    // The fields taken hold what the value held, under no struct's slot
    case DestructTag:
    {
        DestructNode *destruct = (DestructNode *)node;
        PathSet *holds = pwValue(&destruct->exp, 1);
        // The fields not taken die with the statement
        INode *objtype = iexpGetTypeDcl(destruct->exp);
        uint32_t total = objtype->tag == TTupleTag ? ((TupleNode *)objtype)->elems->used
            : objtype->tag == StructTag ? ((StructNode *)objtype)->fields.used : 0;
        for (uint32_t at = 0; at < total; ++at) {
            int taken = 0;
            for (uint32_t i = 0; i < destruct->names->used; ++i)
                taken |= destruct->index[i] == at;
            if (!taken)
                pwTempDies(node, objtype->tag == TTupleTag ? nodesGet(((TupleNode *)objtype)->elems, at)
                    : ((FieldDclNode *)nodelistGet(&((StructNode *)objtype)->fields, at))->vtype, holds);
        }
        return pwCarries(((IExpNode *)node)->vtype) ? pathSetUntagged(holds) : NULL;
    }
    case OrLogicTag:
    case AndLogicTag:
    {
        // The right operand runs on one path only
        LogicNode *logic = (LogicNode *)node;
        pwValue(&logic->lexp, 0);
        uint32_t mark = nlog;
        uint32_t tempmark = ntemps;
        pwValue(&logic->rexp, 0);
        pwTempsEnd(tempmark, NULL);
        // A test of a name that ends the operand ('p is T && f() && p is T') is a new test: the
        // narrowing the condition leaves is on the path that ran it, so what the name's
        // stand-in holds there replaces what the path that skipped it held
        uint32_t stand = 0;
        PathSet *standholds = NULL, *standpending = NULL;
        if (pathLoans) {
            INode *last = logic->rexp;
            while (last->tag == NotLogicTag)
                last = ((LogicNode *)last)->lexp;
            if (last->tag == IsTag && (last->flags & FlagNarrowTest) && !(last->flags & FlagNarrowKeeps)) {
                VarDclNode *tested = pwNamedVar(((CastNode *)last)->exp);
                if (tested && (stand = pathVars[pathVar(tested)].narrow)) {
                    standholds = pathVars[stand].holds;
                    standpending = pathVars[stand].pending;
                }
            }
        }
        PathDelta *path = pathDelta(mark, NULL);
        pathRollback(mark);
        pathJoin(path, 1);
        if (stand)
            pathSetFacts(stand, standholds, standpending);
        return NULL;
    }
    case RefCountTag:
    {
        if (((RefCountNode *)node)->cand == RefCandOpen)
            return pwCandidate(nodep, (RefCountNode *)node, move);
        PathSet *holds = pwValue(&((RefCountNode *)node)->exp, move);
        pwShapeReleased(node, ((IExpNode *)((RefCountNode *)node)->exp)->vtype, PwHookCopy, NULL);
        return holds;
    }
    case HollowTag:
        return ((HollowNode *)node)->exp ? pwValue(&((HollowNode *)node)->exp, move) : NULL;
    case TempTag:
    {
        TempNode *temp = (TempNode *)node;
        PathSet *holds = pwValue(&temp->exp, move);
        if (!temp->kept)
            pwTempDies(node, temp->vtype, holds);
        return holds;
    }
    case DropFlagTag:       // a lock given back, which an earlier walk of the function made
        return NULL;
    case AwaitTag:
        return pwSeam((AwaitNode *)node, move);
    case YieldTag:
        return pwYield((YieldNode *)node);
    case AwaitReplyTag:
    case SizeofTag:
    case NilLitTag:
    case NullLitTag:
    case ULitTag:
    case FLitTag:
    case StringLitTag:
    case AbsenceTag:
    case UnknownTag:
        return NULL;
    default:
        errorUnreachable(node, "a value node the loan walk has no case for");
        return NULL;
    }
}

// What a parameter holds as the walk begins: a caller loan for each part of
// what it lends (LifePart, lifetime.h) -- what its own borrowed reference
// points at, near; and what that holds, far, or what a parameter passed by
// value holds, both near and far, since it stands for what the value's own
// borrows point at and for anything further on -- whole, or, for a struct
// declaring lifetimes, one per slot, tagged with it. A part a type
// parameter's ''static' bound makes global (lifePartStatic) is no loan, as a
// ''static' parameter's is not. What a value holds only ''static' borrows of is
// held the same (lifeHeldStatic): its loans are global, and exist so that a call
// handed two ways to a '&'static uni' it holds sees them.
static PathSet *pwCallerLoans(uint32_t var) {
    INode *parmtype = pathVars[var].var->vtype;
    PathSet *holds = NULL;
    int byvalue = 1;
    if (lifeIsOwnBorrow(parmtype)) {
        if (!lifePartStatic(pwSig, parmtype, LifePartOwn))
            holds = pathSetAdd(holds, loanCaller(var, LifePartOwn));
        byvalue = 0;
    }
    INode *held = lifeHeldStatic(parmtype);
    if (held == NULL)
        return holds;
    StructNode *slotted = lifeSlotted(held);
    uint32_t nparts = slotted ? slotted->lifeparms->count : 1;
    for (uint32_t k = 0; k < nparts; ++k) {
        if (lifePartStatic(pwSig, parmtype, slotted ? LifePartSlot + k : LifePartHeld))
            continue;
        uint32_t entry = slotted ? loanCaller(var, LifePartSlot + k) | ((k + 1) << LoanTagShift)
            : loanCaller(var, LifePartHeld);
        holds = pathSetAdd(holds, entry | LoanFar);
        if (byvalue)
            holds = pathSetAdd(holds, entry);
    }
    return holds;
}

// *********************
// A tie the body does not need (WarnLifetimeTie)
// *********************

// Is this a method a trait requires or supplies, or one of a generic type, whose
// signature is not the author's alone to change?
static int pwTieMethodBound(FnDclNode *fn) {
    INode *owner = inodeGetOwner((INode *)fn);
    if (owner == NULL || owner->tag != StructTag)
        return 0;
    StructNode *st = (StructNode *)owner;
    if ((st->flags & TraitType) || st->genericinfo || st->instnode)
        return 1;
    if (st->basetrait && st->basetrait->tag == StructTag
            && iNsTypeFindFnField((INsTypeNode *)st->basetrait, fn->namesym))
        return 1;
    INode **tp;
    uint32_t cnt;
    if (st->traits) {
        for (nodesFor(st->traits, cnt, tp)) {
            INode *trait = itypeGetTypeDcl(*tp);
            if (trait && trait->tag == StructTag && iNsTypeFindFnField((INsTypeNode *)trait, fn->namesym))
                return 1;
        }
    }
    return 0;
}

// The signature as written, from the function's name to the end of its result,
// with the lifetime ''a' put after the first '&' of each parameter named in
// 'tied', and ''a' (or ''static', 'resultstatic') after the first '&' of the
// result. False when the text is not as expected, or a place for one is not
// found: the caller then says it in words.
static int pwTieSpell(FnDclNode *fn, VarDclNode **tied, uint32_t ntied, int resultlife, int resultstatic,
        char *out, size_t size) {
    const char *src = fn->srcp;
    if (src == NULL)
        return 0;
    const char *open = src;
    while (*open && *open != '(' && *open != '{' && *open != ';' && open - src < 400)
        ++open;
    if (*open != '(')
        return 0;
    const char *name = open;
    while (name > src && name[-1] != ' ' && name[-1] != '\t' && name[-1] != '\n')
        --name;
    size_t used = 0;
    uint32_t seen = 0;
    #define PW_PUT(ch) do { if (used + 1 >= size) return 0; out[used++] = (ch); } while (0)
    for (const char *c = name; c <= open; ++c)
        PW_PUT(*c);
    int depth = 0;
    const char *seg = open + 1;
    const char *c = open + 1;
    for (;; ++c) {
        if (*c == '\0')
            return 0;
        int end = 0;
        if (*c == '(' || *c == '[' || *c == '{')
            ++depth;
        else if ((*c == ']' || *c == '}') && depth > 0)
            --depth;
        else if (*c == ')') {
            if (depth == 0)
                end = 2;
            else
                --depth;
        }
        else if (*c == ',' && depth == 0)
            end = 1;
        if (!end)
            continue;
        // One parameter, seg to c: tied if it is written 'name:'
        const char *p = seg;
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
            ++p;
        const char *id = p;
        while (*p && *p != ':' && *p != ' ' && *p != ',' && *p != ')')
            ++p;
        int is = 0;
        for (uint32_t k = 0; k < ntied && *p == ':'; ++k) {
            Name *nm = tied[k]->namesym;
            if ((size_t)(p - id) == nm->namesz && memcmp(id, &nm->namestr, nm->namesz) == 0) {
                is = 1;
                ++seen;
            }
        }
        int placed = !is;
        for (const char *s = seg; s < c; ++s) {
            PW_PUT(*s);
            if (*s == '&' && !placed) {
                PW_PUT('\'');
                PW_PUT('a');
                if (s + 1 < c && s[1] != ' ' && s[1] != ',' && s[1] != ')')
                    PW_PUT(' ');
                placed = 1;
            }
        }
        if (!placed)
            return 0;
        PW_PUT(*c);
        if (end == 2)
            break;
        seg = c + 1;
    }
    if (seen != ntied)
        return 0;
    // The result: to the body's brace or the end of the line
    const char *res = c + 1;
    while (*res == ' ' || *res == '\t')
        ++res;
    const char *resend = res;
    depth = 0;
    while (*resend && *resend != '\n' && *resend != ';' && !(*resend == '{' && depth == 0)) {
        if (*resend == '[' || *resend == '(')
            ++depth;
        else if (*resend == ']' || *resend == ')')
            --depth;
        ++resend;
    }
    while (resend > res && (resend[-1] == ' ' || resend[-1] == '\t' || resend[-1] == '\r'))
        --resend;
    int placed = !resultlife;
    if (resend > res)
        PW_PUT(' ');
    for (const char *s = res; s < resend; ++s) {
        PW_PUT(*s);
        if (*s == '&' && !placed) {
            const char *life = resultstatic ? "'static" : "'a";
            for (; *life; ++life)
                PW_PUT(*life);
            if (s + 1 < resend && s[1] != ' ')
                PW_PUT(' ');
            placed = 1;
        }
    }
    if (!placed)
        return 0;
    #undef PW_PUT
    out[used] = '\0';
    return 1;
}

int flowPathSigText(FnDclNode *fn, char *out, size_t size) {
    return pwTieSpell(fn, NULL, 0, 0, 0, out, size);
}

// The walk is over and found no error: a parameter borrowed with no lifetime
// named, which the signature ties to the result or to another parameter, whose
// borrow the body never returns nor stores, makes every caller keep it
// borrowed for nothing. An author who writes no lifetime has not said it was
// meant (naming any silences this), and the compiler has read the body.
static void pwTieWarn(FnDclNode *fn, int seams) {
    if (pwSig->lifenamed || seams || fn->genericinfo || fn->instnode || fn->closure || fn->generatedFor
            || (fn->flags & (FlagExtern | FlagInline)) || (fn->dclinfo.facts & DclIntrinsic)
            || fn->value == NULL || fn->value->tag != BlockTag || pwTieMethodBound(fn) || pwTieBlind)
        return;
    // Only this compile's own package: a file under the root file's folder
    if (flowOwnDir == NULL || fn->lexer == NULL || fn->lexer->url == NULL)
        return;
    {
        const char *url = fn->lexer->url;
        const char *dir = flowOwnDir;
        while (*dir && *url) {
            int d = *dir == '\\' ? '/' : *dir;
            int u = *url == '\\' ? '/' : *url;
            if (d != u)
                return;
            ++dir;
            ++url;
        }
        if (*dir)
            return;
        if (flowOwnDir[0] == '\0' && (strchr(url, '/') || strchr(url, '\\')))
            return;
    }
    VarDclNode *unused[16];
    VarDclNode *tied[16];
    uint32_t nunused = 0, ntied = 0;
    int stored = 0;
    int viaresult = itypeCarriesEndingBorrow(pwSig->rettype);
    INode **nodesp;
    uint32_t cnt;
    // Which parameter could another hold a borrow of: one that is a way to store
    int anystore = 0;
    for (nodesFor(pwParms, cnt, nodesp)) {
        INode *pt = ((VarDclNode *)*nodesp)->vtype;
        if (itypeWritableBorrowDepth(pt, 3) > 0) {
            INode *pointee = lifePointee(pt);
            if (itypeCarriesEndingBorrow(pointee ? pointee : pt))
                anystore = 1;
        }
    }
    if (!viaresult && !anystore)
        return;
    for (nodesFor(pwParms, cnt, nodesp)) {
        VarDclNode *parm = (VarDclNode *)*nodesp;
        uint32_t idx = parm->flowindex;
        if (idx == 0 || !pathVars[idx].holder || !itypeCarriesEndingBorrow(parm->vtype))
            continue;
        uint32_t k = 0;
        while (k < npwReached && pwReached[k].var != idx)
            ++k;
        if (k < npwReached) {
            if (ntied < 16)
                tied[ntied++] = parm;
            if (pwReached[k].how & PwReachStored)
                stored = 1;
            continue;
        }
        // The tie binds a caller where the result can carry this borrow, or
        // another parameter, a way to store, can hold it
        int binds = viaresult;
        INode **otherp;
        uint32_t ocnt;
        for (nodesFor(pwParms, ocnt, otherp)) {
            INode *pt = ((VarDclNode *)*otherp)->vtype;
            if (*otherp != (INode *)parm && itypeWritableBorrowDepth(pt, 3) > 0
                    && itypeCarriesEndingBorrow(lifePointee(pt) ? lifePointee(pt) : pt))
                binds = 1;
        }
        if (binds && nunused < 16)
            unused[nunused++] = parm;
    }
    if (nunused == 0)
        return;
    char list[256];
    size_t at = 0;
    list[0] = '\0';
    for (uint32_t u = 0; u < nunused; ++u) {
        Name *nm = unused[u]->namesym;
        at += snprintf(list + at, sizeof(list) - at, "%s'%s'", u == 0 ? "" : u + 1 == nunused ? " and " : ", ",
            &nm->namestr);
        if (at >= sizeof(list) - 40)
            break;
    }
    char sig[1024];
    if (viaresult && !stored && pwTieSpell(fn, tied, ntied, 1, ntied == 0, sig, sizeof(sig)))
        errorMsgNode((INode *)unused[0], WarnLifetimeTie,
            "%s %s never returned or stored, yet a signature with no lifetime named ties every borrow in it together, so callers must keep %s borrowed as long as the result: '%s' separates %s.",
            list, nunused == 1 ? "is" : "are", nunused == 1 ? "it" : "them", sig, nunused == 1 ? "it" : "them");
    else
        errorMsgNode((INode *)unused[0], WarnLifetimeTie,
            "%s %s never returned or stored, yet a signature with no lifetime named ties every borrow in it together, so callers must keep %s borrowed as long as the borrows that are: naming a lifetime on those that are, and none on %s, separates %s.",
            list, nunused == 1 ? "is" : "are", nunused == 1 ? "it" : "them", nunused == 1 ? "this one" : "these",
            nunused == 1 ? "it" : "them");
}

static int flowPathWalkOnce(FnDclNode *fndcl, int loans, int drops, int seams);

// The walk, made again while a candidate for a counted variable's last use
// fails (pathCandFail): a failure only ever adds, so each walk has fewer open
// candidates than the last, and the last holds the candidates that are moves.
// A walk that reported an error is not made again; the function is refused
static int walking = 0;
int flowPathWalking(void) { return walking; }

void flowPathWalk(FnDclNode *fndcl, int loans, int drops, int seams) {
    // The walk's state is file-static, as flow's variable stack is: safe
    // because a walk is never made inside another, which this holds it to (a
    // function checked while one runs has its walk put off: fndcl.c, walknow)
    if (walking) {
        errorUnreachable((INode *)fndcl, "a function the loan walk was asked to walk while walking another");
        return;
    }
    walking = 1;
    int errorsOnEntry = errors;
    // A seam or a generator's yield records what the walk meets, which a walk
    // made again would record twice: its candidates stay copies
    pwCandOff = seams || (yieldAny() && yieldGenOf(fndcl) != NULL);
    while (flowPathWalkOnce(fndcl, loans, drops, seams) && errors == errorsOnEntry)
        ;
    pwCandOff = 0;
    walking = 0;
}

// One walk; true when a candidate failed and the walk is to be made again
static int flowPathWalkOnce(FnDclNode *fndcl, int loans, int drops, int seams) {
    pathCandNew = 0;
    npwCands = 0;
    ++statFns;
    if (loans)
        ++statLoanFns;
    pathLoans = loans;
    pathDrops = drops;
    pwSeams = seams;
    flowShapeRetry = 0;
    pathGpuChoices = flowGpu && loans;
    pwCurFn = fndcl;
    pwRetFirst = NULL;
    pwRetSeen = 0;
    loanWalkBegin();
    if (drops)
        dropWalkBegin();
    int errorsOnEntry = errors;
    nvars = 1;          // index 0 is "not yet met"
    if (varcap == 0)
        pathVars = (PathVar *)pathGrow(pathVars, &varcap, sizeof(PathVar));
    nlog = 0;
    ndecls = 0;
    ntemps = 0;
    ndyings = 0;
    nyields = 0;
    nframes = 0;
    dead = 0;
    pwSawGuard = 0;
    pwQuiet = 0;
    pwArm = 0;
    pwRefused = 0;
    nlockpts = 0;
    npwReached = 0;
    pwTieBlind = 0;
    npwGenSeams = 0;

    // The parameters are variables of the function's block; what a caller lent
    // through one is the caller's to freeze, and outlives the call: each holds
    // its caller loans (pwCallerLoans). One whose lifetime is ''static' holds a
    // global borrow, which is no loan.
    INode **nodesp;
    uint32_t cnt;
    pwSig = (FnSigNode *)fndcl->vtype;
    pwParms = pwSig->parms;
    for (nodesFor(pwParms, cnt, nodesp)) {
        uint32_t index = pathVar((VarDclNode *)*nodesp);
        if (loans && pathVars[index].holder && !lifeIsStatic(((VarDclNode *)*nodesp)->vtype))
            pathSetFacts(index, pwCallerLoans(index), NULL);
    }
    pwBlock((BlockNode *)fndcl->value, 1, 1);
    pwGenFrameJudge();
    int again = pathCandNew > 0 && errors == errorsOnEntry;
    if (drops && !again)
        dropWalkEnd(errors == errorsOnEntry);
    if (nlockpts && errors == errorsOnEntry && !again)
        pwLockApply();
    if (!again && errors == errorsOnEntry)
        pwCandApply();
    if (!again && loans && errors == errorsOnEntry && !flowShapeRetry && !(yieldAny() && yieldGenOf(fndcl) != NULL))
        pwTieWarn(fndcl, seams);

    // A variable's index is the walk's own
    for (uint32_t i = 1; i < nvars; ++i)
        pathVars[i].var->flowindex = 0;
    return again;
}

void flowPathPrint() {
    printf("Path walk: %u functions (%u for loans), %u loops, %u walked again, most walks of one loop %u\n\n",
        statFns, statLoanFns, statLoops, statRewalks, statMostWalks);
}
