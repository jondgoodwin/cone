/** Borrow freezing: loans, their conflicts, and the pending conflicts that
 * fire at a holder's next use
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "ir.h"

#include <assert.h>
#include <memory.h>
#include <stdlib.h>
#include <stdio.h>

// How a loan restricts its source, from the borrow's permission and from the
// path the source is reached by. Cone's 'mut' is shared: other references may
// read and change the value too, so only a source reached as 'uni' (a local,
// or through 'uni' references) can be frozen against them. The mem-permissions.html
// manual page, "From 'uni'", is the rule; flow.md, "The loan walk", the note.
enum LoanKind {
    LoanShared,     // read-only: 'ro' or 'imm' of a 'uni' source; '&imm' of a shared one
    LoanExcl,       // may write: '&uni' of any source
    LoanAlias,      // 'mut', 'mut1' of any source; 'ro' of a shared one: it needs the source only alive
    LoanPin,        // neither: 'opaq', which holds only the address
    LoanCaller,     // what the caller lent through a parameter: frozen by the caller, nothing here conflicts
};

typedef struct {
    INode *site;        // the borrow that made it
    Name *by;           // the method whose returned borrow carries it, for the message, or NULL
    FnDclNode *tiedfn;  // the function naming no lifetime whose result carries it, for the message, or NULL
    ClosureInfo *storeclo;  // a call could store it only through a capture of this closure, else NULL,
    ClosureCap *storecap;   // the capture
    Name *storefn;          // and the function or method called, for the note (loanStoreNote)
    Place place;        // what it borrows
    uint32_t next;      // the next loan with the same root variable
    uint32_t mayhold;   // where in 'maypool' every holder that may hold it on some path is
    uint16_t nmay;
    uint16_t maycap;
    uint8_t kind;       // LoanKind
    uint8_t writes;     // the borrow may write, for the message
    uint8_t imm;        // the borrow is an '&imm' one (row 1059)
    uint8_t part;       // a caller loan: the part of its parameter it lends (LifePart)
    INode *shapecont;   // a borrow into a shape-changing value through a shared path: its struct, else NULL
    INode *shapeowner;  // then, the struct that holds that value as one of its fields, where the borrow was taken
                        // through that field ('x.label.view()': x's struct), else NULL (loanShapeOwnerSet)
    uint8_t shapeownerval;  // and the value sits in that struct (or its list's block), not behind a reference the field holds
    INode **shapedirect;    // a view into a collection held by value, deeper than the lent struct: the collection and each
                            // struct that holds it by value strictly between (the first is the collection), NULL-ended; only
                            // a reference or pointer at one of them reaches it (loanShapeDirectSet), else NULL
    uint32_t source;    // a reference narrowed into an enum's variant, read from a hidden variable that holds one
                        // borrow: that borrow's loan, which says where the enum is (loanShapeSource), else 0
    uint8_t uniq;       // a 'mut' borrow of a place reached as 'uni', held as an alias loan: others (the source by
                        // name, another such borrow) may reach it too
    uint8_t clone;      // a second loan made beside another for the shape check (loanClone)
    uint8_t aliased;    // then, another name for the source has been met while the loan was held (loanAliasMet):
                        // until then the loan is exclusive as an 'uni' source's always was
    uint8_t frozen;     // a borrow that writes, frozen as an exclusive one (loanFreezeWritable)
    uint8_t copied;     // such a borrow, or one of a 'uni' source ('uniq'), has a second name: a copy of
                        // it, or of a value holding it, has been made (loanCopied)
    INode *lazycont;    // a borrow into a collection or enum that changes shape through a source no other name
                        // reaches yet: the container it is marked for if one does (loanShapePromote)
    INode *refcont;     // a view through a reference ('*r', '**m') not marked as it was made: the container
                        // it is marked for once the reference has another name (loanShapeRefView)
    uint8_t refway;     // such a view read through a 'mut' borrow of the reference, marked as it is made:
                        // its roots are the locals along that way (loanRootsNote)
    uint8_t nroots;    // a shape loan whose collection is function-local storage: how many of 'roots' (else 0)
    uint8_t rootsext;   // a shape loan's collection may be storage the function does not own
    uint8_t globalview; // a shape loan's collection is a 'var' global, or reached from one: any call may write it
    uint8_t noholder;   // a call result's loan whose borrows point at what no global could hold (loanNoGlobalHolds)
    uint8_t elemview;   // a receiver's loan whose method returned an element out of the receiver's own block
                        // (loanElemViewSet): a borrow it carries is of that element, wherever else it is reached
    uint32_t roots[3];  // the local variables (walk indexes) whose storage it points into
    uint32_t aliasby;   // a reference narrowed out of a match's own borrow, or a name narrowed by a test: the loan of
                        // the 'mut' borrow of the enum held beside it, which a refusal names, else 0
    uint8_t repoint;    // the loan of a narrowed reference variable itself (loanNarrowName): a call or store that
                        // stores a reference of its type over it points the name elsewhere
    PathSet *way;       // a loan of a place through a reference (place.deref): what the root variable held
                        // where the borrow was made, on any path, which says where the borrow points once the
                        // variable has left scope or been given another reference (loanRootsNote)
    void *unseen;      // a shape loan of what came from behind a trait object ('shapecont' the trait): what the
                        // borrow may point at (flowpath.c, PwUnseen), else NULL
    INode *narrowed;    // held in a value that may point into the concrete value behind a trait object of this
                        // trait: what a downcast, or a function that may have downcast, gives (loanNarrow), else NULL
    INode *hidden;      // then, a borrow that passed a shared owner from there, of what no signature names: it may
                        // not leave the function (loanHiddenLeaves), else NULL
} Loan;

// A pending conflict: 'access' conflicted with 'loan', held by 'holder'. On a
// GPU target, one of kind PendingChosen is instead a holder given where 'loan'
// and 'other' point on paths that joined (loanChosenPending)
typedef struct {
    INode *access;
    uint32_t loan;
    uint32_t other;
    uint32_t holder;
    uint8_t kind;       // PathAccess, or PendingChosen
    uint8_t fired;
} Pending;
#define PendingChosen 0xFF
// A call that could reshape the collection a holder's borrow points into
// (loanShapePend): fired by a use of the holder; 'other' is its ShapeNote
#define PendingShape 0xFD
// A variable's live mark at a seam (loanSeamLive): fired, it records the
// variable as used after the seam, and reports nothing
#define PendingSeamLive 0xFE
// A point where a lock's guard might give its lock back (loanLockLive): fired,
// a holder of the guard's borrow is used after the point, and the point is no
// release. Nothing fired is reported
#define PendingLockLive 0xFC

static Loan *loans = NULL;
static uint32_t nloans = 0;
static uint32_t loancap = 0;
static Pending *pendings = NULL;
static uint32_t npendings = 0;
static uint32_t pendingcap = 0;

// Each loan's holders, a run apiece
static uint32_t *maypool = NULL;
static uint32_t nmaypool = 0;
static uint32_t maypoolcap = 0;

static uint32_t nflights;

// The stand-in for the borrows a generator's 'yield' handed to its caller
// (loanYieldHolder), or 0
static uint32_t yieldHolder = 0;

// While a parameter's pending conflicts are fired for the caller (loanHandedBack),
// that parameter, which a report names; else NULL
static VarDclNode *handedBackBy = NULL;
static void loanUsedText(Pending *pend, INode *usenode, char *used, size_t size);

// The variable whose source another name was met for by the access just made
// (loanAliasMet), for the borrow made next to read; 0 for none. And the loans
// into a shape-changing value through a source no other name reaches yet: marked
// for the shape check once one does (loanShapePromote)
static uint32_t lastEventVar = 0;
static uint32_t *lazyloans = NULL;
static uint32_t nlazyloans = 0;
static uint32_t lazyloancap = 0;
static void loanShapePromote();
static int loanHeldNow(uint32_t id);
static int loanIsView(Loan *loan);
static void loanRootsNote(uint32_t id);

// The loans into a shape-changing value through a shared path (loanShapeMark),
// and what each call that could reshape one was (loanShapePend), a pending
// conflict's 'other'
typedef struct {
    INode *call;
    Name *callee;
    uint8_t why;        // ReshapeWhy
    uint8_t unseen;     // of a loan of what came from behind a virtual reference (Loan.unseen)
} ShapeNote;

static uint32_t *shapeloans = NULL;
static uint32_t nshapeloans = 0;
static uint32_t shapeloancap = 0;
static ShapeNote *shapenotes = NULL;
static uint32_t nshapenotes = 0;
static uint32_t shapenotecap = 0;

// *********************
// A small map from a node (with two numbers) to an id: which loan a borrow
// made, which pending conflict an access recorded against a holder, and which
// accesses were already reported. Slots from an earlier function are told by
// their generation, so a walk does not clear the table.
// *********************

typedef struct {
    void *node;
    uint32_t a;
    uint32_t b;
    uint32_t id;
    uint32_t gen;
} MapSlot;

static MapSlot *map = NULL;
static uint32_t mapcap = 0;     // a power of two
static uint32_t mapused = 0;
static uint32_t mapgen = 0;

static uint32_t mapHash(void *node, uint32_t a, uint32_t b) {
    uint64_t h = (uint64_t)(uintptr_t)node * 0x9E3779B97F4A7C15ull;
    h ^= ((uint64_t)a << 32 | b) * 0xC2B2AE3D27D4EB4Full;
    return (uint32_t)(h >> 32) ^ (uint32_t)h;
}

static MapSlot *mapSlot(void *node, uint32_t a, uint32_t b) {
    uint32_t mask = mapcap - 1;
    uint32_t i = mapHash(node, a, b) & mask;
    while (map[i].gen == mapgen) {
        if (map[i].node == node && map[i].a == a && map[i].b == b)
            return &map[i];
        i = (i + 1) & mask;
    }
    return &map[i];
}

// The map, like every buffer the walk keeps, comes from the compiler's arena,
// small at first: a buffer grown freshly from the system costs a compile more,
// in first touches, than the walk itself does
static void mapGrow() {
    MapSlot *old = map;
    uint32_t oldcap = mapcap;
    mapcap = oldcap ? oldcap << 1 : 64;
    map = (MapSlot *)memAllocBlk(mapcap * sizeof(MapSlot));
    memset(map, 0, mapcap * sizeof(MapSlot));
    uint32_t oldgen = mapgen;
    mapgen = 1;
    mapused = 0;
    for (uint32_t i = 0; i < oldcap; ++i) {
        if (old[i].gen == oldgen && oldgen != 0) {
            MapSlot *slot = mapSlot(old[i].node, old[i].a, old[i].b);
            *slot = old[i];
            slot->gen = mapgen;
            ++mapused;
        }
    }
}

// The id stored for this key, or 0
static uint32_t mapGet(void *node, uint32_t a, uint32_t b) {
    MapSlot *slot = mapSlot(node, a, b);
    return slot->gen == mapgen ? slot->id : 0;
}

static void mapPut(void *node, uint32_t a, uint32_t b, uint32_t id) {
    if ((mapused + 1) * 2 > mapcap)
        mapGrow();
    MapSlot *slot = mapSlot(node, a, b);
    if (slot->gen != mapgen)
        ++mapused;
    slot->node = node;
    slot->a = a;
    slot->b = b;
    slot->id = id;
    slot->gen = mapgen;
}

void loanWalkBegin() {
    if (mapcap == 0)
        mapGrow();
    // A new generation empties the map; at the wrap, clear it for real
    if (++mapgen == 0) {
        memset(map, 0, mapcap * sizeof(MapSlot));
        mapgen = 1;
    }
    mapused = 0;
    nloans = 1;         // loan 0 is "none"
    npendings = 1;
    nmaypool = 0;
    nflights = 0;
    nshapeloans = 0;
    nshapenotes = 0;
    yieldHolder = 0;
    lastEventVar = 0;
    nlazyloans = 0;
}

void loanYieldHolder(uint32_t var) {
    yieldHolder = var;
}

// *********************
// Loans
// *********************

int loanBorrowAccess(INode *perm) {
    uint16_t flags = permGetFlags(perm);
    if (flags & MayWrite)
        return (flags & MayAlias) ? AccessBorrowMut : AccessBorrowUni;
    if (flags & MayRead)
        return itypeGetTypeDcl(perm) == (INode *)immPerm ? AccessBorrowImm : AccessBorrow;
    return AccessBorrowOpaq;
}

static uint8_t loanKindOf(INode *perm, Place *pl) {
    switch (loanBorrowAccess(perm)) {
    case AccessBorrowUni:
        return LoanExcl;
    case AccessBorrowMut:
        // A 'mut' borrow of a place reached as 'uni' is an alias loan too: the source stays usable as
        // one more 'mut' alias (flow.md, "The loan walk"). So is a 'mut1' one, whose copies write
        // (permWriterFlags)
        return pl->shared || (permWriterFlags(perm) & MayAliasWrite) ? LoanAlias : LoanExcl;
    case AccessBorrowImm:
        return LoanShared;
    case AccessBorrow:
        return pl->shared ? LoanAlias : LoanShared;
    default:
        return LoanPin;
    }
}

// 'key' tells apart the loans made at one site: 0, but for the loan of a narrowed
// reference variable beside that of what it points at (loanNarrowName)
static uint32_t loanMakeKeyed(INode *site, Place *pl, INode *perm, uint32_t key) {
    uint32_t id = mapGet(site, 0, key);
    if (id) {
        // Walked again (a loop's next pass), the root may hold more: the borrow points
        // there too, and a mark already made is told
        if (loans[id].place.deref) {
            PathSet *way = pathSetUnion(loans[id].way, pathVars[loans[id].place.var].holds);
            if (way != loans[id].way) {
                loans[id].way = way;
                if (loans[id].shapecont)
                    loanRootsNote(id);
            }
        }
        return id;
    }
    if (nloans > LoanIdMask) {
        errorUnreachable(site, "more loans in one function than an entry of a loan set can name");
        return 0;
    }
    if (nloans >= loancap)
        loans = (Loan *)pathGrow(loans, &loancap, sizeof(Loan));
    id = nloans++;
    Loan *loan = &loans[id];
    loan->site = site;
    loan->by = NULL;
    loan->tiedfn = NULL;
    loan->storeclo = NULL;
    loan->place = *pl;
    loan->mayhold = 0;
    loan->nmay = 0;
    loan->maycap = 0;
    loan->kind = loanKindOf(perm, pl);
    loan->writes = (permGetFlags(perm) & MayWrite) != 0;
    loan->imm = loanBorrowAccess(perm) == AccessBorrowImm;
    loan->part = 0;
    loan->shapecont = NULL;
    loan->shapeowner = NULL;
    loan->shapeownerval = 0;
    loan->shapedirect = NULL;
    loan->source = 0;
    loan->aliasby = 0;
    loan->uniq = loan->kind == LoanAlias && !pl->shared;
    // Another name for the source met by the access that made this borrow: it is one of several
    loan->aliased = loan->uniq && lastEventVar == pl->var;
    loan->clone = 0;
    loan->copied = 0;
    loan->frozen = 0;
    loan->lazycont = NULL;
    loan->refcont = NULL;
    loan->refway = 0;
    loan->nroots = 0;
    loan->rootsext = 0;
    loan->globalview = 0;
    loan->noholder = 0;
    loan->elemview = 0;
    loan->unseen = NULL;
    loan->repoint = 0;
    loan->way = pl->deref ? pathVars[pl->var].holds : NULL;
    loan->narrowed = NULL;
    loan->hidden = NULL;
    // Linked from its root variable, so an access finds it
    loan->next = pathVars[pl->var].loans;
    pathVars[pl->var].loans = id;
    mapPut(site, 0, key, id);
    return id;
}

uint32_t loanMake(INode *site, Place *pl, INode *perm) {
    return loanMakeKeyed(site, pl, perm, 0);
}

// A loan of the place 'pl' that 'site' makes beside its other loans, one for each 'n': what a
// call's result views through a reference its argument lent ('peek(&r)', flowpath.c pwViewLoans)
uint32_t loanMakeView(INode *site, Place *pl, INode *perm, uint32_t n) {
    return loanMakeKeyed(site, pl, perm, 0x20000000u | n);
}

// Is the loan's place in what a shared owning reference holds, where others may write?
// So is one read through a 'uni' reference others may reach ('**o', 'o' an
// 'Rc[mut, &uni T]': Place.uniway)
int loanThroughSharedOwner(uint32_t loan) {
    Loan *l = &loans[loan];
    return l->kind != LoanCaller
        && (l->place.uniway || (l->place.shwrite && (l->place.owned || l->place.ownertype != NULL)));
}

// Does the loan leave its place writable by another name: a 'mut' borrow of a place
// reached as 'uni', or a borrow through a shared path that only needs it alive? A clone
// is not asked: the loan it was made beside is held with it
int loanLeavesWriters(uint32_t loan) {
    return loans[loan].kind == LoanAlias && !loans[loan].clone;
}

// Is the loan a read-only borrow of a place reached as 'uni' that a 'mut' borrow held now
// reaches too? It refuses no store made through that borrow. A clone is not asked, as above
// (one made of this loan would be asked in turn on each pass of a loop)
int loanBesideWriter(uint32_t loan) {
    Loan *l = &loans[loan];
    return l->kind == LoanShared && !l->clone && !l->place.shared && loanMutAliasAt(&l->place) != 0;
}

// Is the loan a borrow of a place reached through a shared path that writes by it ('*a' for
// 'a &mut Uni[T]', a field through '&mut' or 'Rc[mut]', a 'var' global)? It needs the
// place only alive, so a store over what the place holds is let through
int loanSharedWriters(uint32_t loan) {
    return loans[loan].kind == LoanAlias && loans[loan].place.shwrite;
}

// A copy of 'base' for a second loan beside it, at 'site': of the same place and kind, but
// for the caller to say; nothing holds it yet and it is marked for no shape check
static uint32_t loanClone(INode *site, uint32_t base) {
    if (nloans > LoanIdMask) {
        errorUnreachable(site, "more loans in one function than an entry of a loan set can name");
        return 0;
    }
    if (nloans >= loancap)
        loans = (Loan *)pathGrow(loans, &loancap, sizeof(Loan));
    uint32_t id = nloans++;
    Loan *loan = &loans[id];
    *loan = loans[base];
    loan->site = site;
    loan->by = NULL;
    loan->tiedfn = NULL;    // 'storeclo' stays the base's: a clone is what a shape refusal names
    loan->mayhold = 0;
    loan->nmay = 0;
    loan->maycap = 0;
    loan->writes = 0;
    loan->imm = 0;
    loan->shapecont = NULL;
    loan->shapeowner = NULL;
    loan->shapeownerval = 0;
    loan->shapedirect = NULL;
    loan->source = 0;
    loan->uniq = 0;
    loan->clone = 1;
    loan->aliased = 0;
    loan->copied = 0;
    loan->frozen = 0;
    loan->aliasby = 0;
    loan->lazycont = NULL;
    loan->refcont = NULL;
    loan->refway = 0;
    loan->nroots = 0;
    loan->rootsext = 0;
    loan->globalview = 0;
    loan->noholder = 0;
    loan->elemview = 0;
    loan->unseen = NULL;
    loan->repoint = 0;
    loan->hidden = NULL;
    loan->next = 0;     // linked from no variable: no access meets it unless the caller links it
    return id;
}

// A second loan made beside 'base', an argument's own, for the shape check: a call's result
// may borrow from what that argument reaches through a shared owner (flowpath.c,
// pwReachShared), which the argument's loan, of the handle alone, says nothing of. Its place
// is the base's root variable and nothing more, taken as reached through a shared path past
// an owner: it freezes nothing the base does not, and what it points into is never storage
// the function owns. Keyed by the argument and 'n', the container's index among its own
uint32_t loanMakeReach(INode *site, uint32_t n, uint32_t base) {
    uint32_t key = 0x40000000u | n;
    uint32_t id = mapGet(site, 0, key);
    if (id)
        return id;
    id = loanClone(site, base);
    if (id == 0)
        return 0;
    Loan *loan = &loans[id];
    loan->place.nsteps = 0;
    loan->place.shared = 1;
    loan->place.sharedlen = 0;
    loan->place.shwrite = 1;
    loan->place.owned = 1;
    loan->place.ownertype = NULL;
    loan->place.referent = NULL;
    loan->place.slotted = NULL;
    loan->place.slots = 0;
    loan->place.via = 0;
    loan->place.narrow = 0;
    // A caller loan's clone stays the caller's, so a result handed out keeps its lifetime. It
    // is not linked from its parameter: no access here meets it
    if (loan->kind != LoanCaller) {
        loan->kind = LoanAlias;
        loan->next = pathVars[loan->place.var].loans;
        pathVars[loan->place.var].loans = id;
    }
    mapPut(site, 0, key, id);
    return id;
}

// As loanMakeReach, for a container the place 'base' lends owns, which another name for the
// place may store over ('base' leaves writers). The place stays the base's own, so a store or
// a call reaches the loan by the names that reach that place, and a field beside it is apart.
// It refuses nothing by itself, so no access meets it: the base, held beside it, already does.
// Keyed by the argument, the base and 'n'
uint32_t loanMakeOwned(INode *site, uint32_t n, uint32_t base) {
    uint32_t key = 0x50000000u | n;
    uint32_t id = mapGet(site, base, key);
    if (id)
        return id;
    id = loanClone(site, base);
    if (id)
        mapPut(site, base, key, id);
    return id;
}

// A caller loan is not linked from its parameter: no access here meets it.
// Each part's is keyed by the parameter and the part, apart from every other
// key the map holds: a borrow's (site, 0, 0), a report's (node, 0, 1) and a
// pending conflict's (access, loan, holder), whose loan is never 0.
#define loanCallerKey(part) (0x80000000u | (part))
uint32_t loanCaller(uint32_t var, uint32_t part) {
    VarDclNode *parm = pathVars[var].var;
    uint32_t id = mapGet(parm, 0, loanCallerKey(part));
    if (id)
        return id;
    if (nloans > LoanIdMask) {
        errorUnreachable((INode *)parm, "more loans in one function than an entry of a loan set can name");
        return 0;
    }
    if (nloans >= loancap)
        loans = (Loan *)pathGrow(loans, &loancap, sizeof(Loan));
    id = nloans++;
    Loan *loan = &loans[id];
    loan->site = (INode *)parm;
    loan->by = NULL;
    loan->tiedfn = NULL;
    loan->storeclo = NULL;
    memset(&loan->place, 0, sizeof(Place));
    loan->place.var = var;
    loan->place.deref = 1;
    loan->next = 0;
    loan->mayhold = 0;
    loan->nmay = 0;
    loan->maycap = 0;
    loan->kind = LoanCaller;
    loan->writes = 0;
    loan->imm = 0;
    loan->part = (uint8_t)part;
    loan->shapecont = NULL;
    loan->shapeowner = NULL;
    loan->shapeownerval = 0;
    loan->shapedirect = NULL;
    loan->source = 0;
    loan->aliasby = 0;
    loan->uniq = 0;
    loan->clone = 0;
    loan->aliased = 0;
    loan->copied = 0;
    loan->frozen = 0;
    loan->lazycont = NULL;
    loan->refcont = NULL;
    loan->refway = 0;
    loan->nroots = 0;
    loan->rootsext = 0;
    loan->globalview = 0;
    loan->noholder = 0;
    loan->elemview = 0;
    loan->unseen = NULL;
    loan->way = NULL;
    loan->narrowed = NULL;
    loan->hidden = NULL;
    mapPut(parm, 0, loanCallerKey(part), id);
    return id;
}

// A downcast's value, or what a function that may have downcast gives, holds 'id': the loan
// to hold instead. A caller's loan is one per part of its parameter, so it takes a second of
// the same part that carries the trait; any other loan carries it itself
uint32_t loanNarrow(uint32_t id, INode *trait) {
    if (loans[id].narrowed)
        return id;
    if (loans[id].kind != LoanCaller) {
        loans[id].narrowed = trait;
        return id;
    }
    uint32_t made = mapGet(trait, id, 0xC0000000u);
    if (made)
        return made;
    if (nloans > LoanIdMask) {
        errorUnreachable(loans[id].site, "more loans in one function than an entry of a loan set can name");
        return id;
    }
    if (nloans >= loancap)
        loans = (Loan *)pathGrow(loans, &loancap, sizeof(Loan));
    made = nloans++;
    loans[made] = loans[id];
    loans[made].narrowed = trait;
    loans[made].mayhold = 0;
    loans[made].nmay = 0;
    loans[made].maycap = 0;
    mapPut(trait, id, 0xC0000000u, made);
    return made;
}

uint32_t loanNarrowedLoan(PathSet *set) {
    for (uint32_t i = 0; set && i < set->cnt; ++i) {
        if (loans[loanOf(set->ids[i])].narrowed)
            return loanOf(set->ids[i]);
    }
    return 0;
}

INode *loanNarrowedIn(PathSet *set) {
    uint32_t loan = loanNarrowedLoan(set);
    return loan ? loans[loan].narrowed : NULL;
}

void loanHiddenSet(uint32_t loan, INode *trait) {
    loans[loan].narrowed = trait;
    loans[loan].hidden = trait;
}

INode *loanHidden(uint32_t loan) {
    return loans[loan].hidden;
}

uint32_t loanOwnNext(uint32_t var, uint32_t loan) {
    uint32_t id = loan ? loans[loan].next : pathVars[var].loans;
    while (id && (loans[id].kind == LoanCaller || loans[id].place.deref))
        id = loans[id].next;
    return id;
}

uint32_t loanMayHolder(uint32_t loan, uint32_t k) {
    return k < loans[loan].nmay ? maypool[loans[loan].mayhold + k] : 0;
}

uint32_t loanRoot(uint32_t loan) {
    return loans[loan].place.var;
}

int loanThrough(uint32_t loan) {
    return loans[loan].place.deref;
}

int loanWrites(uint32_t loan) {
    return loans[loan].writes;
}

uint32_t loanViaVar(uint32_t loan) {
    return loans[loan].kind == LoanCaller || loans[loan].place.deref ? loans[loan].place.var : 0;
}

int loanNamesThrough(uint32_t loan, uint32_t var) {
    return loans[loan].kind != LoanCaller && loans[loan].place.deref && loans[loan].place.var == var;
}

int loanWhole(uint32_t loan) {
    return loans[loan].place.nsteps == 0 && !loans[loan].place.far;
}

// A variable whose storage outlives every call: a global, or a static
static int loanVarIsGlobal(VarDclNode *var) {
    return var->scope == 0 || (var->flags & FlagStatic);
}

// Why a borrow of a thread-local may not last past the code that took it
static const char *loanThreadLocalWhy = " A thread-local is the current worker's copy; after the 'await' this code may run on another worker, so a borrow of it cannot be kept across the 'await'.";

// A thread-local variable: a global, but each worker has its own copy of it
int loanVarIsThreadLocal(VarDclNode *var) {
    return var->scope == 0 && (var->dclinfo.facts & DclThreadLocal);
}

// A borrow of a thread-local, whole or through its parts (not through a
// reference stored in it): it names the copy of the worker running the code
// that took it, and the code may change worker at a seam (Bug 87)
int loanIsThreadLocal(uint32_t id) {
    Loan *loan = &loans[id];
    return loan->kind != LoanCaller && !loan->place.deref
        && loanVarIsThreadLocal(pathVars[loan->place.var].var);
}

int loanOfGlobal(uint32_t id) {
    return loans[id].kind != LoanCaller && loanVarIsGlobal(pathVars[loans[id].place.var].var)
        && !loanIsThreadLocal(id);
}

int loanIsLocal(uint32_t id) {
    Loan *loan = &loans[id];
    // A thread-local counts with the function's own storage: its borrow ends
    // at a seam and may be stored nowhere that outlives the call
    return loan->kind != LoanCaller && !loan->place.deref
        && (!loanVarIsGlobal(pathVars[loan->place.var].var) || loanVarIsThreadLocal(pathVars[loan->place.var].var));
}

uint32_t loanLocalIn(PathSet *set) {
    if (set == NULL)
        return 0;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if (loanIsLocal(loanOf(set->ids[i])))
            return loanOf(set->ids[i]);
    }
    return 0;
}

// Is this the type of a borrowed reference?
static int loanIsBorrowType(INode *type) {
    return (type->tag == RefTag || type->tag == ArrayRefTag || type->tag == VirtRefTag)
        && itypeGetTypeDcl(((RefNode *)type)->region) == borrowRef;
}

// May a reference to a 'referent' point at what this near loan borrows? Where
// the walk could not tell near from far -- the reference is a call's result,
// or was read through another reference -- its near loans hold some of what
// it points at holds too. A loan of a struct of another type than the
// referent is one of those (a borrow is coerced only to a trait, its own or a
// base's, or to a slice), and so is the caller loan of a parameter that is no
// reference, which stands for the borrows it holds. Anything not known to be
// one may be what it points at.
static int loanMayBePointee(Loan *loan, INode *referent) {
    if (referent == NULL)
        return 1;
    INode *borrowed;
    if (loan->kind == LoanCaller) {
        INode *parmtype = itypeGetTypeDcl(pathVars[loan->place.var].var->vtype);
        if (!loanIsBorrowType(parmtype))
            return 0;
        // What a parameter's reference points at holds: a reference holding
        // that may point anywhere in it
        if (loan->part != LifePartOwn)
            return 1;
        borrowed = ((RefNode *)parmtype)->vtexp;
    }
    else {
        INode *sitetype = iexpGetTypeDcl(loan->site);
        if (!loanIsBorrowType(sitetype))
            return 1;
        borrowed = ((RefNode *)sitetype)->vtexp;
    }
    INode *b = itypeGetTypeDcl(borrowed);
    INode *r = itypeGetTypeDcl(referent);
    return b == r || b->tag != StructTag || r->tag != StructTag
        || (b->flags & TraitType) || (r->flags & TraitType);
}

int loanMayPointOut(PathSet *refholds, INode *referent, int beyond) {
    if (refholds == NULL)
        return 1;
    int local = 0;
    for (uint32_t i = 0; i < refholds->cnt; ++i) {
        // A far loan is held where the reference points, not pointed at
        if ((refholds->ids[i] & LoanFar) && !beyond)
            continue;
        uint32_t id = loanOf(refholds->ids[i]);
        Loan *loan = &loans[id];
        // A reborrow through another reference points where that one does,
        // and what that one held came along with it
        if ((loan->kind != LoanCaller && loan->place.deref) || !loanMayBePointee(loan, referent))
            continue;
        if (!loanIsLocal(id) || loan->place.owned)
            return 1;
        local = 1;
    }
    return !local;
}

uint32_t loanAt(INode *site) {
    return mapGet(site, 0, 0);
}

// The parameter a caller loan stands for
static VarDclNode *loanParm(uint32_t id) {
    return pathVars[loans[id].place.var].var;
}

uint32_t loanCallerApart(FnSigNode *sig, PathSet *set, INode *wanted) {
    if (set == NULL)
        return 0;
    uint32_t n = set->cnt;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t id = loanOf(set->ids[i]);
        if (loans[id].kind != LoanCaller)
            continue;
        // A loan tagged with its slot of a type-argument result need only flow to that slot
        uint32_t tag = loanTag(set->ids[i]);
        int flows = tag && lifeTpSlotted(wanted)
            ? lifePartFlowsSlots(sig, loanParm(id)->vtype, loans[id].part, wanted, 1u << (tag - 1), 1)
            : lifePartFlows(sig, loanParm(id)->vtype, loans[id].part, wanted);
        if (!flows)
            return id;
    }
    return 0;
}

// The type of what a reference holding the caller loan 'id' near points at:
// what the parameter's own reference points at, or, for what that holds,
// what the held borrows point at -- for a struct declaring lifetimes, the
// struct itself, whose slots each hold their own
static INode *loanCallerPlace(uint32_t id) {
    INode *parmtype = loanParm(id)->vtype;
    if (loans[id].part == LifePartOwn)
        return lifePointee(parmtype);
    INode *held = lifeHeldStatic(parmtype);
    if (held == NULL)
        return lifePointee(parmtype);
    return loans[id].part == LifePartHeld ? lifePointee(held) : held;
}

// Whether the loans an arena reference holds are to be checked. One holding no
// loan but what was stored through it was made by a route the walk does not
// follow (from a raw pointer, as DynArena's 'alloc' reaches its inner arena,
// where the cast leaves the reference no loan at all): that, and only that, is
// trusted, as every such cast is. Any other is checked, whether the walk can
// place it or not. A loan the reference holds that a caller lent through the
// parameter the arena was reached by ('root', the root of the place the store
// goes through; NULL where the arena is no place the walk follows, and then any
// caller loan) says it was reached through that parameter, not made from a raw
// pointer, even when what is stored carries the same loan (Bug 68: 'self.h.ar'
// storing '&self.n').
int loanArenaChecked(PathSet *stored, PathSet *arenaholds, VarDclNode *root) {
    for (uint32_t i = 0; arenaholds && i < arenaholds->cnt; ++i) {
        uint32_t hid = loanOf(arenaholds->ids[i]);
        if (!pathSetHasLoan(stored, hid)
            || (loans[hid].kind == LoanCaller
                && (itypeIsArena(lifePointee(loanParm(hid)->vtype)) || root == NULL || loanParm(hid) == root)))
            return 1;
    }
    return 0;
}

// Does a value of this type hold a plain arena, through a reference or
// pointer or by value, in a field (depth-limited)?
static int loanFieldReachesArena(INode *type, int depth) {
    if (type == NULL || depth > 6)
        return 0;
    INode *dcl = itypeGetTypeDcl(type);
    if (dcl == NULL)
        return 0;
    switch (dcl->tag) {
    case RefTag:
    case PtrTag:
        return loanFieldReachesArena(((RefNode *)dcl)->vtexp, depth + 1);
    case StructTag: {
        if (itypeIsArena(dcl))
            return depth > 0 && !lifeSlotted(dcl);
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&((StructNode *)dcl)->fields, cnt, nodesp)) {
            if (loanFieldReachesArena(((IExpNode *)*nodesp)->vtype, depth + 1))
                return 1;
        }
        return 0;
    }
    default:
        return 0;
    }
}

// Whether a store through a reference holding 'refholds' is into a node of an
// arena (the plain 'Arena', not a 'DynArena', whose keys have their own rule)
// that a caller may keep past this function, by a route that tells the body
// nothing of what else the caller lent: an arena reached through a struct's
// field whose root a caller lent (the arena a parameter points at is checked
// by loanStoredApart, as every signature's, elided or named). That route is seen two
// ways: the pin an arena's method made of its receiver's place in this body
// (viafield), or, where a helper made the node or the reference and left no
// pin here, a far loan of a parameter whose type holds an arena in a field
// (heldfield). The second is not asked of a reference reached from a
// parameter that is not assignable ('let') by field steps and dereferences
// alone ('byparm'): it can land only in a place the parameter's type shows,
// which a caller's own check sees. The arena hides a node only from a
// reference that came out of a call, held in a local or in a 'var' parameter
// given one; so a local copy of a parameter (let s2 = s;) is refused too,
// though it shows no more than the parameter does. The arena's
// finalizers may read what is stored, so such a store takes only what the
// arena was lent.
//
// Bug 65: a node of an arena reached through a parameter takes only what the
// arena was lent. The handle's lifetime and the insides' are two: a caller lends
// a holder ('Hd { ar: &mut Arena }') under one lifetime, but the nodes live as
// long as the arena. So heldfield is asked even of a reference reached by
// parameter (byparm): that reference may have been overwritten by a call's
// result, a node of the arena, and the caller never asks (a holder has
// writable-borrow depth 0). The exception (#992): a node whose death reads no
// borrow ('readsnothing') may hold a shorter one, as nothing reads it later.
int loanArenaNodeBarred(PathSet *refholds, int byparm, int readsnothing) {
    if (refholds == NULL)
        return 0;
    int caller = 0, viafield = 0, heldfield = 0;
    for (uint32_t i = 0; i < refholds->cnt; ++i) {
        uint32_t id = loanOf(refholds->ids[i]);
        if (loans[id].kind == LoanCaller) {
            caller = 1;
            INode *place = lifePointee(loanParm(id)->vtype);
            // The arena a parameter points at: loanStoredApart checks it
            if (itypeIsArena(place) && !lifeSlotted(place))
                ;
            else if ((!byparm || !readsnothing) && (refholds->ids[i] & LoanFar) && loanFieldReachesArena(place, 0))
                heldfield = 1;
        }
        else if (loans[id].kind == LoanPin && loans[id].site->tag == FnCallTag) {
            // The pin an arena's method makes of its receiver's place: the
            // arena is a field of a struct (a step), or a reference read from
            // one (far)
            FnCallNode *call = (FnCallNode *)loans[id].site;
            INode *recvtype = call->args && call->args->used ? iexpGetTypeDcl(nodesGet(call->args, 0)) : NULL;
            INode *place = recvtype && recvtype->tag == RefTag ? ((RefNode *)recvtype)->vtexp : NULL;
            if (place && itypeIsArena(place) && !lifeSlotted(place)
                    && (loans[id].place.nsteps > 0 || loans[id].place.far))
                viafield = 1;
        }
    }
    return (viafield && caller) || heldfield;
}

uint32_t loanArenaApart(PathSet *stored, PathSet *arenaholds, VarDclNode *root, VarDclNode **through) {
    if (stored == NULL)
        return 0;
    uint32_t nstored = stored->cnt;
    if (!loanArenaChecked(stored, arenaholds, root))
        return 0;
    for (uint32_t k = 0; k < nstored; ++k) {
        uint32_t sid = loanOf(stored->ids[k]);
        if (loans[sid].kind != LoanCaller)
            continue;
        // Bug 48's exception: what the parameter the arena was reached by
        // lent the caller belongs to that arena
        int owned = 0;
        if (arenaholds != NULL) {
            for (uint32_t i = 0; i < arenaholds->cnt; ++i) {
                uint32_t hid = loanOf(arenaholds->ids[i]);
                if (loans[hid].kind == LoanCaller && loanParm(hid) == loanParm(sid)
                        && itypeIsArena(lifePointee(loanParm(hid)->vtype))) {
                    owned = 1;
                    break;
                }
            }
        }
        if (!owned) {
            *through = arenaholds && arenaholds->cnt
                ? loanParm(loanOf(arenaholds->ids[0])) : loanParm(sid);
            return sid;
        }
    }
    return 0;
}

// Does a written type show a borrow of its own, one the signature writes
// (an unnamed '&i32' in 'Vec[&i32]')? A type parameter shows none: what it
// holds is hidden, whatever it is instantiated with.
static int loanWritesBorrow(INode *type) {
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
    {
        RefNode *ref = (RefNode *)type;
        if (itypeGetTypeDcl(ref->region) == borrowRef)
            return 1;
        return loanWritesBorrow(ref->vtexp);
    }
    case PtrTag:
        return loanWritesBorrow(((StarNode *)type)->vtexp);
    case ArrayTag:
        return loanWritesBorrow(arrayElemType(type));
    case TTupleTag:
    {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((TupleNode *)type)->elems, cnt, nodesp)) {
            if (loanWritesBorrow(*nodesp))
                return 1;
        }
        return 0;
    }
    case NameUseTag:
    {
        LifeUse *lifeuse = ((NameUseNode *)type)->lifeuse;
        if (lifeuse && lifeuse->typeargs) {
            INode **nodesp;
            uint32_t cnt;
            for (nodesFor(lifeuse->typeargs, cnt, nodesp)) {
                if (loanWritesBorrow(*nodesp))
                    return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

// Do two parameters, the first the one written through, share one written
// lifetime name so that a store between them is tied by it? Only where the
// borrows the first's place holds are hidden: a type parameter's (a closure's
// captures), which no signature writes, sit under the reference reaching
// them, so by the elided signature's one-name rule they take that name.
// Jon's rule (11 Nov): an unnamed borrow a signature WRITES, inside a
// signature that writes names, is a fresh name of its own, so in
// 'g: &'a mut Vec[&i32]' the inner '&i32' is not 'a, and 'v: &'a i32' is
// refused there. The two are told apart by whether the written type shows a
// borrow beneath the reference (loanWritesBorrow), not by elided versus named.
int loanSameOwnName(INode *a, INode *b) {
    INode *ad = itypeGetTypeDcl(a), *bd = itypeGetTypeDcl(b);
    if (ad->tag != RefTag || bd->tag != RefTag)
        return 0;
    if (loanWritesBorrow(((RefNode *)ad)->vtexp))
        return 0;
    Name *name = ((RefNode *)ad)->lifename;
    return name != NULL && name == ((RefNode *)bd)->lifename;
}

uint32_t loanStoredApart(FnSigNode *sig, PathSet *stored, PathSet *refholds, int beyond, uint32_t landing,
        VarDclNode **through) {
    if (refholds == NULL || stored == NULL)
        return 0;
    uint32_t n = refholds->cnt;
    uint32_t nstored = stored->cnt;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t id = refholds->ids[i];
        if ((id & LoanFar) && !beyond)
            continue;
        id = loanOf(id);
        if (loans[id].kind != LoanCaller)
            continue;
        VarDclNode *parm = loanParm(id);
        INode *place = loanCallerPlace(id);
        // A place of a type that cannot hold a borrow anywhere (itypeHoldsNoBorrow)
        // takes none, so nothing stored can land in it
        if (itypeHoldsNoBorrow(place))
            continue;
        // Nor does one that shows no borrow at all, 'static ones included (an
        // arena holds borrows its type does not show, so it is always asked).
        // The same for the unnamed lifetime as for a named one, and the same
        // question lifeCarry asks of a call
        if (!itypeMayHoldStoredBorrow(place))
            continue;
        int slotted = lifeSlotted(place) != NULL;
        // A generic instance's type arguments are its slots too (row 1410): a store whose field
        // is known is tested against that slot alone
        int tpslotted = !slotted && lifeTpSlotted(place) != NULL;
        // The field a store lands in is known only where it is in what the
        // parameter's own reference points at
        uint32_t slots = loans[id].part == LifePartOwn && !beyond ? landing : 0;
        for (uint32_t k = 0; k < nstored; ++k) {
            uint32_t sid = loanOf(stored->ids[k]);
            if (loans[sid].kind != LoanCaller)
                continue;
            VarDclNode *sparm = loanParm(sid);
            uint32_t spart = loans[sid].part;
            // What belongs to the arena a parameter points at is no foreign
            // borrow to it: the stored loan and the place come from the same
            // parameter, which points at a 'NoLoanMut' container (Bug 48's
            // exception). A borrow from another parameter, a second arena's
            // included, still goes through the order below.
            if (sparm == parm && itypeIsArena(place))
                continue;
            // A node reached through 'ar: &'a mut Arena' takes what is named
            // 'a as well. The arena's finalizers may reach the node, so the
            // caller answers for it: each such call counts as a store into
            // the arena (pwCallStores)
            if (itypeIsArena(place) && !lifeSlotted(place) && parm->vtype->tag == RefTag
                    && ((RefNode *)parm->vtype)->lifename
                    && lifePartFlows(sig, sparm->vtype, spart, parm->vtype))
                continue;
            int flows;
            if ((slotted || tpslotted) && slots)
                flows = lifePartFlowsSlots(sig, sparm->vtype, spart, place, slots, 0);
            // What the parameter's own struct holds, moved within it to a
            // field not known: the caller's view of its slots keeps it where
            // it was, so it must be at home in every one
            else if (slotted && sparm == parm && spart != LifePartOwn)
                flows = lifePartFlowsSlots(sig, sparm->vtype, spart, place, LifeAllSlots, 1);
            else
                flows = lifePartFlows(sig, sparm->vtype, spart, place);
            // One name ties: the borrows a place shows only unnamed (a type
            // argument's, as a closure's captures) sit under the reference
            // reaching them, so a borrow of that reference's own name may be
            // stored there, as an elided signature's one name may. The body
            // is then legal, and the caller is held to the tie.
            if (!flows && !slotted && loans[id].part <= LifePartHeld && spart == LifePartOwn
                    && loanSameOwnName(parm->vtype, sparm->vtype) && lifeHolds(place, NULL))
                flows = 1;
            if (!flows) {
                *through = parm;
                return sid;
            }
        }
    }
    return 0;
}

// A caller loan for a part holding only ''static' borrows (lifeHeldStatic): the
// borrows it stands for are global, so it is no caller's borrow to escape or
// to keep out of a ''static' place. It exists only so a call handed two ways
// through it sees the sharing.
static int loanStaticOnly(uint32_t id) {
    return loans[id].kind == LoanCaller && loans[id].part != LifePartOwn
        && lifeHeld(loanParm(id)->vtype) == NULL;
}

uint32_t loanNotGlobalIn(PathSet *set) {
    if (set == NULL)
        return 0;
    uint32_t n = set->cnt;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t id = loanOf(set->ids[i]);
        if ((loans[id].kind == LoanCaller && !loanStaticOnly(id)) || loanIsLocal(id))
            return id;
    }
    return 0;
}

int loanIsGlobal(uint32_t id) {
    return (loans[id].kind != LoanCaller || loanStaticOnly(id)) && !loanIsLocal(id);
}

uint32_t loanNotBoundIn(FnSigNode *sig, PathSet *set, Name *bound) {
    if (set == NULL)
        return 0;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if (!(set->ids[i] & LoanFar))
            continue;
        uint32_t id = loanOf(set->ids[i]);
        if (loanIsLocal(id))
            return id;
        if (loans[id].kind == LoanCaller && !loanStaticOnly(id)
            && !lifePartOutlives(sig, loanParm(id)->vtype, loans[id].part, bound))
            return id;
    }
    return 0;
}

uint32_t loanNotStaticIn(FnSigNode *sig, PathSet *set) {
    if (set == NULL)
        return 0;
    uint32_t n = set->cnt;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t id = loanOf(set->ids[i]);
        if (loanIsLocal(id))
            return id;
        if (loans[id].kind == LoanCaller && !loanStaticOnly(id)
            && !lifePartOutlives(sig, loanParm(id)->vtype, loans[id].part, staticLifeName))
            return id;
    }
    return 0;
}

uint32_t loanNotGlobalInAs(PathSet *set, int near, int far) {
    if (set == NULL)
        return near || far ? loanNotGlobalIn(set) : 0;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if ((set->ids[i] & LoanFar) ? !far : !near)
            continue;
        uint32_t id = loanOf(set->ids[i]);
        if ((loans[id].kind == LoanCaller && !loanStaticOnly(id)) || loanIsLocal(id))
            return id;
    }
    return 0;
}

void loanHeldBy(uint32_t var, PathSet *holds) {
    for (uint32_t i = 0; i < holds->cnt; ++i) {
        Loan *loan = &loans[loanOf(holds->ids[i])];
        uint16_t k;
        for (k = 0; k < loan->nmay; ++k) {
            if (maypool[loan->mayhold + k] == var)
                break;
        }
        if (k < loan->nmay)
            continue;
        // A full run moves to the pool's end, twice the size
        if (loan->nmay == loan->maycap) {
            uint16_t cap = loan->maycap ? loan->maycap << 1 : 2;
            while (nmaypool + cap > maypoolcap)
                maypool = (uint32_t *)pathGrow(maypool, &maypoolcap, sizeof(uint32_t));
            memcpy(&maypool[nmaypool], &maypool[loan->mayhold], loan->nmay * sizeof(uint32_t));
            loan->mayhold = nmaypool;
            loan->maycap = cap;
            nmaypool += cap;
        }
        maypool[loan->mayhold + loan->nmay++] = var;
        // A writing reborrow through a reference, kept by another variable ('let b = &mut *r'),
        // is another name for what that reference borrows, as a copy of it is. A variable the
        // compiler made to keep one is not
        if (loan->writes && loan->place.deref && loan->place.shared && loan->place.var != var
                && !loanIsView(loan) && !loanVarIsMade(pathVars[var].var))
            loanCopied(pathVars[loan->place.var].holds);
    }
}

// Is it a borrow into a collection or enum that changes shape, of the contents and not the
// whole ('&mut (*r)[0]')?
static int loanIsView(Loan *loan) {
    return loan->lazycont != NULL || loan->shapecont != NULL;
}

int loanVarIsMade(VarDclNode *var) {
    return var->namesym == tempName || var->namesym == anonName;
}

static int loanSetNames(PathSet *set, uint32_t id) {
    for (uint32_t i = 0; set && i < set->cnt; ++i) {
        if (loanOf(set->ids[i]) == id)
            return 1;
    }
    return 0;
}

// Is the loan carried beneath a view among these: held by the reference the view is through?
// A copy of the view then gives that reference's borrow no second name
static int loanBeneathView(PathSet *holds, uint32_t id) {
    for (uint32_t i = 0; i < holds->cnt; ++i) {
        Loan *view = &loans[loanOf(holds->ids[i])];
        if (loanOf(holds->ids[i]) != id && loanIsView(view) && view->place.deref
                && loanSetNames(pathVars[view->place.var].holds, id))
            return 1;
    }
    return 0;
}

// A '&mut' borrow of a place reached as 'uni' is the only name for what it borrows, besides
// the source's own, until a second is made: a copy of the reference, or of a value holding
// it, or a reborrow through it that is kept. Then it excludes nothing through itself: each
// view held through a reference holding it, frozen against that one name, is marked for the
// shape check, and so is each made later. The borrow's own source is no more aliased than
// it was (loanAliasMet), a copy reaching only what the borrow does. So too of one a call
// returned, frozen since against the source's name (loanFreezeWritable), which stays frozen
void loanCopied(PathSet *holds) {
    if (holds == NULL)
        return;
    int met = 0;
    for (uint32_t i = 0; i < holds->cnt; ++i) {
        uint32_t id = loanOf(holds->ids[i]);
        if ((loans[id].uniq || loans[id].frozen) && !loans[id].copied && !loanBeneathView(holds, id)) {
            loans[id].copied = 1;
            met = 1;
        }
    }
    if (!met)
        return;
    for (uint32_t id = 1; id < nloans; ++id) {
        Loan *view = &loans[id];
        INode *cont = view->lazycont ? view->lazycont : view->refcont;
        if (view->shapecont || cont == NULL || !view->place.deref || !loanHeldNow(id))
            continue;
        PathSet *way = pathVars[view->place.var].holds;
        for (uint32_t i = 0; way && i < way->cnt; ++i) {
            if (loans[loanOf(way->ids[i])].copied) {
                loanShapeMark(id, cont);
                break;
            }
        }
    }
}

// Is 'pl' a part of what its root reference points at, reached by value from it (a field of
// '*self', and fields, tuple elements and array elements of that)? An owner's referent, a
// folded field and a path cut short are not told
static int loanPlaceBesideRoot(Place *pl) {
    if (!pl->deref || pl->far || pl->nsteps == 0 || pl->nsteps >= PlaceMaxSteps || pl->referent == NULL)
        return 0;
    INode *type = pl->referent;
    for (uint8_t i = 0; i < pl->nsteps; ++i) {
        uintptr_t step = pl->steps[i];
        INode *dcl = itypeGetTypeDcl(type);
        type = NULL;
        if (step == PlaceStepElem) {
            if (dcl->tag == ArrayTag)
                type = arrayElemType(dcl);
        }
        else if ((step & 3) == 2) {
            if (dcl->tag == TTupleTag && (step >> 2) < ((TupleNode *)dcl)->elems->used)
                type = nodesGet(((TupleNode *)dcl)->elems, (uint32_t)(step >> 2));
        }
        else if ((step & 3) == 0 && dcl->tag == StructTag) {
            INode **nodesp;
            uint32_t cnt;
            for (nodelistFor(&((StructNode *)dcl)->fields, cnt, nodesp)) {
                FieldDclNode *field = (FieldDclNode *)*nodesp;
                if ((uintptr_t)field->namesym == step && !field->hop)
                    type = field->vtype;
            }
        }
        if (type == NULL)
            return 0;
    }
    return 1;
}

// A far loan is of what a borrowed reference read through the root's referent points at
// ('self.text', 'self.buf'), which the referent does not own: a field of the referent beside
// it, or the borrow field itself, is somewhere else, and changing it neither frees nor moves
// what is borrowed. So no access of such a part meets the loan, where
// - that reference may alias ('mut', 'ro', 'imm', 'mut1'), so handing it out ('&mut
//   self.text', a swap) gives nobody more than reading it does. A 'uni' one is the only way
//   to what is borrowed, and whoever is handed the field has it
// The part may hold an owner or a collection, and be released or replaced: a value that
// borrows from what it owns itself can be neither lent writably (loanSelfLent, row 1049)
// nor moved (loanSelfMoved, row 1067), so what the loan reads is not freed by changing a
// part of the referent beside the field
static int loanBesideFar(Loan *loan, Place *pl) {
    return loan->place.far && loan->place.shared && loan->place.sharedlen == 0
        && loanPlaceBesideRoot(pl);
}

// Does this access, of the place 'pl', conflict with this live loan? A
// read-only loan lets its source be read and borrowed read-only again; a loan
// that may write lets nothing touch the source but itself; a loan of a source
// reached through a shared path, which others may read and change anyway,
// needs the source only to stay alive, and to promise no more than it does,
// so it refuses only an '&uni' or '&imm' borrow of it besides moving,
// replacing and ending it; an '&opaq' loan holds only the address, so only
// moving, replacing or ending the source conflicts with it.
static int loanConflictsAs(int access, uint8_t kind, Loan *loan, Place *pl) {
    if (kind == LoanCaller || loanBesideFar(loan, pl))
        return 0;
    // A place on the way to the shared path -- the field holding a 'Rc[mut, T]'
    // owner the loan was reached through -- the loan reads: changing the
    // owner there would end what it borrows
    if (kind == LoanAlias && pl->nsteps < loan->place.sharedlen)
        kind = LoanShared;
    switch (access) {
    case AccessRead:
    case AccessBorrow:
        return kind == LoanExcl;
    case AccessBorrowImm:
        return kind == LoanExcl || kind == LoanAlias;
    case AccessWrite:
    case AccessBorrowMut:
        return kind == LoanExcl || kind == LoanShared;
    case AccessBorrowUni:
        return kind != LoanPin;
    case AccessMove:
    case AccessReplace:
    case AccessEnd:
        return 1;
    default:    // AccessBorrowOpaq reads and writes nothing
        return 0;
    }
}

static int loanConflicts(int access, Loan *loan, Place *pl) {
    return loanConflictsAs(access, loan->kind, loan, pl);
}

// Do two paths from one root overlap? Only two different fields are disjoint.
static int placeOverlaps(Place *a, Place *b) {
    uint8_t n = a->nsteps < b->nsteps ? a->nsteps : b->nsteps;
    for (uint8_t i = 0; i < n; ++i) {
        uintptr_t sa = a->steps[i];
        uintptr_t sb = b->steps[i];
        if (sa != sb && (sa & 1) == 0 && (sb & 1) == 0)
            return 0;
    }
    return 1;
}

// The pending conflict of this access with this loan, held by this holder
static uint32_t loanPending(INode *access, int kind, uint32_t loan, uint32_t holder) {
    uint32_t id = mapGet(access, loan, holder);
    if (id)
        return id;
    if (npendings >= pendingcap)
        pendings = (Pending *)pathGrow(pendings, &pendingcap, sizeof(Pending));
    id = npendings++;
    Pending *pend = &pendings[id];
    pend->access = access;
    pend->loan = loan;
    pend->other = 0;
    pend->holder = holder;
    pend->kind = (uint8_t)kind;
    pend->fired = 0;
    mapPut(access, loan, holder, id);
    return id;
}

static void loanPend(INode *node, int access, uint32_t loan, uint32_t holder) {
    PathVar *hv = &pathVars[holder];
    if (!pathSetHasLoan(hv->holds, loan))
        return;
    uint32_t pend = loanPending(node, access, loan, holder);
    if (!pathSetHas(hv->pending, pend))
        pathSetFacts(holder, hv->holds, pathSetAdd(hv->pending, pend));
    // What a 'yield' handed out is used by the caller whenever it likes, until
    // the generator ends: a conflict is reported where it is made
    if (holder == yieldHolder)
        loanUse(holder, node);
}

// Is any holder holding this loan now?
static int loanHeldByHolder(uint32_t id) {
    Loan *loan = &loans[id];
    for (uint16_t k = 0; k < loan->nmay; ++k) {
        if (pathSetHasLoan(pathVars[maypool[loan->mayhold + k]].holds, id))
            return 1;
    }
    return 0;
}

// An access an alias loan of a 'uni' source lets through, as one of a shared path's does:
// a read, a read-only borrow, a 'mut' borrow, a write. Anything else conflicts with it.
static int loanAliasLets(int access) {
    return access == AccessRead || access == AccessBorrow || access == AccessBorrowMut || access == AccessWrite;
}

// A borrow into a collection or enum that changes shape, through a type that holds another
// one by value (a struct wrapping a list: its method lends a borrow of an element), is a
// borrow into the inner one's storage too. The shape check asks whether a call reshapes the
// outer type, which pushing onto the field does not; so a change to the inner collection
// through a place in the outer is refused where the loan is, as the exclusive loan it was
// before refused it: a write or a mutable borrow of a place, of a shape-changing type held
// by value inside the loan's container
static int loanInnerChange(Loan *loan, int access, INode *node) {
    INode *cont = loan->shapecont ? loan->shapecont : loan->lazycont;
    if (cont == NULL || cont->tag != StructTag || (access != AccessWrite && access != AccessBorrowMut)
        || node == NULL || !isExpNode(node))
        return 0;
    INode *type = iexpGetTypeDcl(node);
    if (type != NULL && access == AccessBorrowMut) {
        if (type->tag != RefTag && type->tag != ArrayRefTag)
            return 0;
        type = itypeGetTypeDcl(((RefNode *)type)->vtexp);
    }
    if (type == NULL || type == cont || type->tag != StructTag || !shapeChanging((StructNode *)type))
        return 0;
    return (reshapeReach(cont, type, 0) & ReachContained) != 0;
}

// The source of a 'mut' borrow of a place reached as 'uni' is reached by another name: the
// access made would have been refused while the borrow was held, were the source frozen as
// a 'uni' one always was. Not an error, but the source is no longer exclusive: the loans
// into a collection that changes shape through it are marked for the shape check, as
// they are through a shared path (parts (a) and (b) of its rule, the store check, the
// enum rule), and a read-only loan of it excludes no writer
static void loanAliasMet(uint32_t var) {
    lastEventVar = var;
    loanShapePromote();
}

// Set while an access is made that the shape check also asks of its views
static int accessSkipsViews = 0;

// An access made through a borrow of the reference a loan is rooted at (flowpath.c,
// pwAccessBeyond), of every loan but a view the shape check follows, which has asked
// of the store or the call already: one fault is reported once, by that check
void loanAccessBeyond(Place *pl, int access, INode *node) {
    accessSkipsViews = 1;
    loanAccess(pl, access, node);
    accessSkipsViews = 0;
}

void loanAccess(Place *pl, int access, INode *node) {
    lastEventVar = 0;
    if (nflights)
        loanFlightAccess(pl, access, node);
    int met = 0;
    for (uint32_t id = pathVars[pl->var].loans; id; id = loans[id].next) {
        Loan *loan = &loans[id];
        if (loan->uniq && loan->kind == LoanAlias && loanAliasLets(access) && loan->place.deref == pl->deref
            && placeOverlaps(&loan->place, pl) && loanConflictsAs(access, LoanExcl, loan, pl) && loanHeldByHolder(id)
            && !loanInnerChange(loan, access, node)) {
            loan->aliased = 1;
            met = 1;
        }
    }
    if (met)
        loanAliasMet(pl->var);
    for (uint32_t id = pathVars[pl->var].loans; id; id = loans[id].next) {
        Loan *loan = &loans[id];
        if (loan->place.deref != pl->deref || !placeOverlaps(&loan->place, pl)
                || (accessSkipsViews && loanShapeMayMark(id)))
            continue;
        if (!(loan->kind == LoanAlias && loanInnerChange(loan, access, node)
                ? loanConflictsAs(access, LoanExcl, loan, pl) : loanConflicts(access, loan, pl)))
            continue;
        for (uint16_t k = 0; k < loan->nmay; ++k)
            loanPend(node, access, id, maypool[loan->mayhold + k]);
    }
}

uint32_t loanSeamEnds(PathSet *holds) {
    if (loanNotGlobalIn(holds) == 0)
        return 0;
    // The borrow the holder was given is the one to name: a near loan, which
    // is where it points -- one of this function's own storage, else a
    // reborrow through a reference, whose own loans end with it
    for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t i = 0; i < holds->cnt; ++i) {
            uint32_t id = loanOf(holds->ids[i]);
            if ((holds->ids[i] & LoanFar) || loans[id].kind == LoanCaller)
                continue;
            if (pass == 0 ? loanIsLocal(id) : loans[id].place.deref)
                return id;
        }
    }
    return loanNotGlobalIn(holds);
}

uint32_t loanSeamPending(INode *seam, uint32_t loan, uint32_t holder) {
    return loanPending(seam, AccessSeam, loan, holder);
}

// A borrow the generator owns the ground of: of one of its locals, or into the
// generator itself, the storage its parameters held by value are in, reached
// through its own 'self' without crossing another reference. The generator is a
// value that moves between the calls that resume it, so neither stays put
// across a seam. A reborrow through a reference it holds -- a parameter
// '&Tree', whose referent is not the generator's -- does, and so does what the
// caller lent through 'self'.
int loanIsGenOwn(uint32_t id) {
    Loan *loan = &loans[id];
    if (loan->kind == LoanCaller)
        return 0;
    if (loanIsLocal(id))
        return 1;
    return loan->place.deref && !loan->place.far && pathVars[loan->place.var].var->namesym == selfName;
}

uint32_t loanGenOwnIn(PathSet *set) {
    if (set == NULL)
        return 0;
    uint32_t n = set->cnt;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t id = loanOf(set->ids[i]);
        if (loanIsGenOwn(id))
            return id;
    }
    return 0;
}

uint32_t loanYieldPending(INode *seam, uint32_t loan, uint32_t holder) {
    return loanPending(seam, AccessYield, loan, holder);
}

// Keyed by the seam, the holder, and a middle number no loan's id reaches:
// apart from a pending conflict's key, a report's (node, 0, 1), a caller
// loan's and a choice's (bit 30)
uint32_t loanSeamLive(INode *seam, uint32_t var) {
    uint32_t id = mapGet(seam, 0x20000000u, var);
    if (id)
        return id;
    if (npendings >= pendingcap)
        pendings = (Pending *)pathGrow(pendings, &pendingcap, sizeof(Pending));
    id = npendings++;
    Pending *pend = &pendings[id];
    pend->access = seam;
    pend->loan = 0;
    pend->other = 0;
    pend->holder = var;
    pend->kind = PendingSeamLive;
    pend->fired = 0;
    mapPut(seam, 0x20000000u, var, id);
    return id;
}

// The live mark of the lock guard 'guard' at a point that follows the
// statement 'site' (kind 0), or begins the block 'site' (kind 1): a pending
// entry that any use of a holder of the guard's borrow fires, from there on,
// on any path. Keyed apart from every other key the map holds by its first
// number, which no loan's id reaches.
uint32_t loanLockLive(INode *site, int kind, uint32_t guard) {
    uint32_t key = (kind ? 0x38000000u : 0x30000000u);
    uint32_t id = mapGet(site, key, guard);
    if (id)
        return id;
    if (npendings >= pendingcap)
        pendings = (Pending *)pathGrow(pendings, &pendingcap, sizeof(Pending));
    id = npendings++;
    Pending *pend = &pendings[id];
    pend->access = site;
    pend->loan = 0;
    pend->other = 0;
    pend->holder = guard;
    pend->kind = PendingLockLive;
    pend->fired = 0;
    mapPut(site, key, guard, id);
    return id;
}

int loanLockStillLive(uint32_t id) {
    return pendings[id].fired;
}

int loanSetRootedAt(PathSet *set, uint32_t root) {
    if (set == NULL)
        return 0;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if (loans[loanOf(set->ids[i])].place.var == root)
            return 1;
    }
    return 0;
}

// *********************
// Reporting
// *********************

static uint32_t loanColumn(INode *node) {
    return (uint32_t)(node->srcp - node->linep) + 1;
}

// Is a loan's source a temporary: one that ends with its statement (a
// stand-in, pwTemp), or one a variable's initializer keeps to the end of its
// block (a hidden local, varDclExtend)?
enum LoanTemp {
    LoanTempNone,
    LoanTempStatement,
    LoanTempBlock,
};
static int loanTempKind(Place *pl) {
    PathVar *pv = &pathVars[pl->var];
    if (pv->temp)
        return LoanTempStatement;
    return pv->var->namesym == tempLocalName ? LoanTempBlock : LoanTempNone;
}

// The name of a loan's source, as the reader would write it
static char *loanSourceName(Place *pl, char *buf, size_t size) {
    VarDclNode *var = pathVars[pl->var].var;
    if (loanTempKind(pl) != LoanTempNone)
        snprintf(buf, size, "the temporary made at %u:%u", var->linenbr, loanColumn((INode *)var));
    else
        snprintf(buf, size, "%s%s", pl->deref ? "*" : "", &var->namesym->namestr);
    return buf;
}

// How long a temporary lasts, for a message
static char *loanTempEnds(int kind) {
    return kind == LoanTempStatement ? "ends with its statement" : "lasts to the end of its block";
}

// Where a loan was made, as the reader would find it: at the borrow, or, for
// one a method's returned borrow carries, at the call ("by 'alloc' at 5:11")
static char *loanWhere(Loan *loan, char *buf, size_t size) {
    if (loan->by)
        snprintf(buf, size, "by '%s' at %u:%u", &loan->by->namestr, loan->site->linenbr, loanColumn(loan->site));
    else
        snprintf(buf, size, "at %u:%u", loan->site->linenbr, loanColumn(loan->site));
    return buf;
}

// What an access attempts, for the message
static char *loanAttempt(int access) {
    switch (access) {
    case AccessRead: return "read";
    case AccessBorrow: return "borrowed";
    case AccessBorrowMut: return "borrowed mutably";
    case AccessBorrowImm: return "borrowed as 'imm'";
    case AccessBorrowUni: return "borrowed as 'uni'";
    case AccessMove: return "moved";
    case AccessEnd: return "ended";
    default: return "changed";
    }
}

static char *loanCaptureAdvice(uint32_t loan, char *buf, size_t size);

void loanHiddenLeaves(INode *node, uint32_t loan, int how) {
    // Once, and not beside loanEscape's report of the same node
    if (mapGet(node, 0, 1))
        return;
    mapPut(node, 0, 1, 1);
    char where[160];
    loanWhere(&loans[loan], where, sizeof(where));
    Name *trait = ((StructNode *)loans[loan].narrowed)->namesym;
    errorMsgNode(node, ErrorEscape,
        "%s a borrow (made %s) reached from a '%s' trait object narrowed to a concrete type and then past a shared owner, where it may outlive this function. A caller can't see what a downcast reaches, so another holder of the owner could free it unseen. Copy the value out, or have '%s' offer it through a method or a 'pub' field.",
        how == LoanEscapeReturn ? "Returned here is" : how == LoanEscapeStore ? "Stored here is" : "Handed to a call that could store it is",
        where, &trait->namestr, &trait->namestr);
}

void loanEscape(INode *node, uint32_t loan, int how) {
    // Once, though a loop's body is walked again
    if (mapGet(node, 0, 1))
        return;
    mapPut(node, 0, 1, 1);
    // A caller loan escapes only by a store into a global (pwStoreEscapes)
    if (loans[loan].kind == LoanCaller) {
        errorMsgNode(node, ErrorEscape,
            "Stored into a global, the value carries the borrow the caller lent through '%s', which the global would outlive: only a global borrow may be stored in a global.",
            &loanParm(loan)->namesym->namestr);
        return;
    }
    char srcname[128];
    char where[160];
    loanSourceName(&loans[loan].place, srcname, sizeof(srcname));
    loanWhere(&loans[loan], where, sizeof(where));
    int temp = loanTempKind(&loans[loan].place);
    if (temp != LoanTempNone) {
        if (how == LoanEscapeReturn)
            errorMsgNode(node, ErrorEscape,
                "Returned value carries a borrow of a temporary (made %s), which %s: the borrow would outlive it.",
                where, loanTempEnds(temp));
        else
            errorMsgNode(node, how == LoanEscapeStore ? ErrorEscape : ErrorCallEscape,
                "%s where it may outlive this function, a value carries a borrow of a temporary (made %s), which %s.",
                how == LoanEscapeStore ? "Stored" : how == LoanEscapeJoin
                    ? "Joined in one value with a borrow that reaches beyond this function, so that it could be stored there"
                    : "Handed to a call that could store it", where,
                loanTempEnds(temp));
        return;
    }
    if (loanIsThreadLocal(loan)) {
        errorMsgNode(node, how == LoanEscapeStore || how == LoanEscapeReturn ? ErrorEscape : ErrorCallEscape,
            "%s a borrow of the thread-local '%s' (made %s) where it may outlive this function: a thread-local is the current worker's copy, so a borrow of it is good only within the code that took it, and may not be stored in an actor's field, a global or a message, or be a 'static borrow. Read the value instead, or take the borrow again where it is used.",
            how == LoanEscapeStore ? "Stored here is" : how == LoanEscapeReturn ? "Returned here is"
                : "A value here carries", srcname, where);
        return;
    }
    char advice[400];
    loanCaptureAdvice(loan, advice, sizeof(advice));
    switch (how) {
    case LoanEscapeReturn:
        errorMsgNode(node, ErrorEscape,
            "Returned value carries a borrow of '%s' (made %s), which it would outlive: '%s' belongs to this function.%s",
            srcname, where, srcname, advice);
        break;
    case LoanEscapeStore:
        errorMsgNode(node, ErrorEscape,
            "Stored where it may outlive this function, the value carries a borrow of '%s' (made %s), which belongs to this function.%s",
            srcname, where, advice);
        break;
    case LoanEscapeJoin:
        errorMsgNode(node, ErrorCallEscape,
            "Borrowed references that share one lifetime are made one value here, and one could be stored where it would outlive the value it points to: a part carries a borrow of '%s' (made %s), and another part reaches beyond this function.%s",
            srcname, where, advice);
        break;
    default:
        errorMsgNode(node, ErrorCallEscape,
            "Call could store a borrowed reference where it would outlive the value it points to: an argument carries a borrow of '%s' (made %s), and another reaches beyond this function.%s",
            srcname, where, advice);
        break;
    }
}

uint32_t loanNamedThroughIn(PathSet *set, uint32_t var) {
    if (set == NULL)
        return 0;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        // Not a place reached through a borrowed reference the value holds in a
        // field ('*self.src'): that is where the field points, not the value's
        // own storage
        if (loanNamesThrough(loanOf(set->ids[i]), var) && !loans[loanOf(set->ids[i])].place.far)
            return loanOf(set->ids[i]);
    }
    return 0;
}

// A place as the reader writes it: 'self.buf.items' for fields walked from a
// reference variable, which names what the variable points at; a step that is
// not a field ends the path with '[..]'
static char *loanPlaceName(Place *pl, char *buf, size_t size) {
    size_t n = (size_t)snprintf(buf, size, "%s%s", pl->nsteps == 0 && pl->deref ? "*" : "",
        &pathVars[pl->var].var->namesym->namestr);
    for (uint32_t i = 0; i < pl->nsteps && n < size; ++i) {
        if (pl->steps[i] & 3) {
            snprintf(buf + n, size - n, "[..]");
            break;
        }
        n += (size_t)snprintf(buf + n, size - n, ".%s", &((Name *)pl->steps[i])->namestr);
    }
    return buf;
}

void loanSelfStore(INode *node, uint32_t loan, Place *target, int how) {
    if (mapGet(node, 0, 1))
        return;
    mapPut(node, 0, 1, 1);
    char borrowed[160];
    char stored[160];
    char where[160];
    loanPlaceName(&loans[loan].place, borrowed, sizeof(borrowed));
    loanPlaceName(target, stored, sizeof(stored));
    loanWhere(&loans[loan], where, sizeof(where));
    errorMsgNode(node, ErrorSelfStore,
        "%s '%s', the value carries a borrow of '%s' (made %s). Both are parts of the one value the caller lent, which the caller may change or move while the borrow is still held: a value may not keep a borrow of its own storage after the call. Store an index or offset into '%s' instead, or hold the buffer somewhere else and borrow it from there.",
        how == LoanEscapeStore ? "Stored into" : how == LoanEscapeJoin
            ? "Joined in one value with a borrow that could be stored into" : "Handed to a call that could store it into",
        stored, borrowed, where, borrowed);
}

// How a caller loan is named in a message: its parameter, and, for a slot of
// a struct declaring lifetimes, the slot's lifetime there
static char *loanLentThrough(uint32_t loan, char *buf, size_t size) {
    VarDclNode *parm = loanParm(loan);
    Name *life = NULL;
    if (loans[loan].part >= LifePartSlot) {
        INode *held = lifeHeld(parm->vtype);
        life = held ? lifeSlotName(held, loans[loan].part - LifePartSlot) : NULL;
    }
    if (life)
        snprintf(buf, size, "'%s' (its '%s')", &parm->namesym->namestr, &life->namestr);
    else
        snprintf(buf, size, "'%s'", &parm->namesym->namestr);
    return buf;
}

// One fault is told once. A closure's body is walked again as a function of
// its own, a walk generation later, with fresh loan numbers and fresh nodes,
// so the node key below no longer holds: the fault is keyed on its source
// position, how it escaped, and the borrow and variable it names. (An error
// ends the compile, so the list stays short.)
typedef struct ApartTold {
    char *srcp;
    int how;
    uint64_t named;
} ApartTold;
static ApartTold *apartTold;
static size_t apartToldN, apartToldCap;

// Was it told: and if not, now it is
static int loanApartToldBefore(INode *node, const char *lent, VarDclNode *through, int how) {
    uint64_t named = 14695981039346656037ULL;
    const char *t = through ? &through->namesym->namestr : "";
    for (const char *c = lent; *c; ++c)
        named = (named ^ (uint8_t)*c) * 1099511628211ULL;
    for (const char *c = t; *c; ++c)
        named = (named ^ (uint8_t)*c) * 1099511628211ULL;
    for (size_t i = 0; i < apartToldN; ++i)
        if (apartTold[i].srcp == node->srcp && apartTold[i].how == how && apartTold[i].named == named)
            return 1;
    if (apartToldN == apartToldCap) {
        apartToldCap = apartToldCap ? apartToldCap * 2 : 16;
        ApartTold *grown = (ApartTold *)memAllocBlk(apartToldCap * sizeof(ApartTold));
        if (apartToldN)
            memcpy(grown, apartTold, apartToldN * sizeof(ApartTold));
        apartTold = grown;
    }
    apartTold[apartToldN++] = (ApartTold){node->srcp, how, named};
    return 0;
}

void loanApart(INode *node, uint32_t loan, VarDclNode *through, int how) {
    if (mapGet(node, 0, 1))
        return;
    mapPut(node, 0, 1, 1);
    char lent[160];
    loanLentThrough(loan, lent, sizeof(lent));
    // A trial's report is counted, not printed, and does not stand for the real one
    if (!errorSilent && loanApartToldBefore(node, lent, through, how))
        return;
    switch (how) {
    case LoanEscapeReturn:
    {
        // A closure's 'self' has a lifetime no source can write, so what the
        // closure keeps can only be lent by the hand-written form
        VarDclNode *parm = loanParm(loan);
        int kept = loans[loan].part == LifePartOwn
            && closureOfStruct(itypeGetDerefTypeDcl(parm->vtype)) != NULL;
        errorMsgNode(node, ErrorEscape,
            "Returned value carries the borrow the caller lent through %s, whose lifetime the result's type does not name, nor one ordered shorter by its 'where' clause or by what its types imply. Lifetimes named apart are unrelated: only a borrow of a lifetime the result names, or a global one, may be returned.%s",
            lent, kept
                ? " 'self' is the closure itself, so this borrows what the closure keeps: write the closure as a struct whose '()' method names the lifetime the result borrows from it."
                : "");
        break;
    }
    case LoanEscapeStore:
        errorMsgNode(node, ErrorEscape,
            "Stored where '%s' points, the value carries the borrow the caller lent through %s, whose lifetime is not one held there, nor ordered longer than one by a 'where' clause or by what the signature's types imply. Lifetimes named apart are unrelated.",
            &through->namesym->namestr, lent);
        break;
    case LoanEscapeJoin:
        errorMsgNode(node, ErrorCallEscape,
            "Borrowed references that share one lifetime are made one value here, and one could store the borrow the caller lent through %s where '%s' points, which holds no borrow of its lifetime, nor of one ordered shorter by a 'where' clause or by what the signature's types imply. Lifetimes named apart are unrelated.",
            lent, &through->namesym->namestr);
        break;
    default:
        errorMsgNode(node, ErrorCallEscape,
            "Call could store the borrow the caller lent through %s where '%s' points, which holds no borrow of its lifetime, nor of one ordered shorter by a 'where' clause or by what the signature's types imply. Lifetimes named apart are unrelated. If the value is a call's result, name which parameter it comes from: the same lifetime on that parameter and on the result.",
            lent,&through->namesym->namestr);
        break;
    }
}

// A closure's own borrow of a variable its body names is the loan of a borrow
// the compiler made (RefNode.capture): the variable, else NULL
static Name *loanCaptured(uint32_t loan) {
    INode *site = loans[loan].site;
    if (loans[loan].kind == LoanCaller || site == NULL || site->tag != BorrowTag || !((RefNode *)site)->capture
        || !isNameUseNode(((RefNode *)site)->vtexp))
        return NULL;
    return ((NameUseNode *)((RefNode *)site)->vtexp)->namesym;
}

// What to do about it, as a sentence: list the variable, so the closure holds
// its own copy and is lifetime-limited by nothing in this function; for 'self',
// the members or a handle. Empty where the loan is no closure's.
static char *loanCaptureAdvice(uint32_t loan, char *buf, size_t size) {
    Name *capname = loanCaptured(loan);
    buf[0] = '\0';
    if (capname == NULL)
        return buf;
    if (capname == selfName)
        snprintf(buf, size,
            " The closure borrows 'self' because its body names members of the object it is in, and kept where it outlives this call it would point at an object it may outlive: copy the members it needs into its list ('[tag = tag]'), or capture a counted handle to the object (an Rc or an Arc) instead of 'self'.");
    else
        snprintf(buf, size,
            " The closure borrows '%s' because its body names it: list it to give the closure its own copy instead, 'fn (...) [%s] ... { ... }'.",
            &capname->namestr, &capname->namestr);
    return buf;
}

void loanNotGlobal(INode *node, uint32_t loan, Name *tparm) {
    if (mapGet(node, 0, 1))
        return;
    mapPut(node, 0, 1, 1);
    char srcname[128];
    char where[160];
    char why[200];
    char advice[400];
    loanSourceName(&loans[loan].place, srcname, sizeof(srcname));
    if (tparm)
        snprintf(why, sizeof(why), "The type parameter %s is bounded by ''static' ('%s + 'static'), so what is handed in for it must hold only global borrows, but it carries",
            &tparm->namestr, &tparm->namestr);
    else
        snprintf(why, sizeof(why), "This parameter's lifetime is ''static', so what is handed to it must be global, but it carries");
    if (loans[loan].kind == LoanCaller)
        errorMsgNode(node, tparm ? ErrorLifetimeBound : ErrorCallEscape,
            "%s the borrow the caller lent through '%s'.",
            why, &loanParm(loan)->namesym->namestr);
    else
        errorMsgNode(node, tparm ? ErrorLifetimeBound : ErrorCallEscape,
            "%s a borrow of '%s' (made %s).%s",
            why, srcname, loanWhere(&loans[loan], where, sizeof(where)), loanCaptureAdvice(loan, advice, sizeof(advice)));
}

void loanNotGlobalStatic(INode *node, uint32_t loan, Name *strname, Name *field) {
    if (mapGet(node, 0, 1))
        return;
    mapPut(node, 0, 1, 1);
    char what[200];
    char hint[300];
    hint[0] = '\0';
    if (field) {
        snprintf(what, sizeof(what), "The field '%s' holds only ''static' borrows", &field->namestr);
        // The spelling for a struct holding a borrow that ends: a lifetime
        // it declares, which a value of it is held to
        snprintf(hint, sizeof(hint),
            " A struct that holds a borrow of a local or of what a caller lent declares a lifetime for it: 'struct %s['a] { %s: &'a ...; }'.",
            strname ? &strname->namestr : "H", &field->namestr);
    }
    else
        snprintf(what, sizeof(what), "This place's type holds only ''static' borrows");
    if (loans[loan].kind == LoanCaller) {
        errorMsgNode(node, ErrorEscape,
            "%s, so what is put in it must be global (a borrow of a global or a literal, or one already ''static'), but this value carries the borrow the caller lent through '%s'.%s",
            what, &loanParm(loan)->namesym->namestr, hint);
        return;
    }
    char srcname[128];
    char where[160];
    char advice[400];
    loanSourceName(&loans[loan].place, srcname, sizeof(srcname));
    errorMsgNode(node, ErrorEscape,
        "%s, so what is put in it must be global (a borrow of a global or a literal, or one already ''static'), but this value carries a borrow of '%s' (made %s).%s%s",
        what, srcname, loanWhere(&loans[loan], where, sizeof(where)),
        loanIsThreadLocal(loan) ? "" : hint,
        loanIsThreadLocal(loan) ? " A thread-local is the current worker's copy, so a borrow of it is never 'static: it is good only within the code that took it." : loanCaptureAdvice(loan, advice, sizeof(advice)));
}

void loanNotBound(INode *node, uint32_t loan, Name *bound) {
    if (mapGet(node, 0, 1))
        return;
    mapPut(node, 0, 1, 1);
    char srcname[128];
    char where[160];
    if (loans[loan].kind == LoanCaller) {
        char lent[160];
        errorMsgNode(node, ErrorLifetimeBound,
            "A virtual reference bounded by '%s' points at a value whose borrows all last '%s', but this one holds the borrow the caller lent through %s, whose lifetime is not ordered at least as long by a 'where' clause or by what the signature's types imply.",
            &bound->namestr, &bound->namestr, loanLentThrough(loan, lent, sizeof(lent)));
        return;
    }
    loanSourceName(&loans[loan].place, srcname, sizeof(srcname));
    char advice[400];
    errorMsgNode(node, ErrorLifetimeBound,
        "A virtual reference bounded by '%s' points at a value whose borrows all last '%s', but this one holds a borrow of '%s' (made %s), which belongs to this function.%s",
        &bound->namestr, &bound->namestr, srcname, loanWhere(&loans[loan], where, sizeof(where)),
        loanCaptureAdvice(loan, advice, sizeof(advice)));
}

void loanNotBoxable(INode *node, uint32_t loan) {
    if (mapGet(node, 0, 1))
        return;
    mapPut(node, 0, 1, 1);
    char srcname[128];
    char where[160];
    if (loans[loan].kind == LoanCaller) {
        char lent[160];
        errorMsgNode(node, ErrorLifetimeBound,
            "An owning virtual reference ('Uni[Trait]', 'Rc[Trait]') names no lifetime, so it may outlive any borrow: the value made one may hold only global borrows, as if bounded by ''static'. This one holds the borrow the caller lent through %s, which is not ordered to last ''static'.",
            loanLentThrough(loan, lent, sizeof(lent)));
        return;
    }
    loanSourceName(&loans[loan].place, srcname, sizeof(srcname));
    char advice[400];
    errorMsgNode(node, ErrorLifetimeBound,
        "An owning virtual reference ('Uni[Trait]', 'Rc[Trait]') names no lifetime, so it may outlive any borrow: the value made one may hold only global borrows, as if bounded by ''static'. This one holds a borrow of '%s' (made %s), which belongs to this function.%s",
        srcname, loanWhere(&loans[loan], where, sizeof(where)), loanCaptureAdvice(loan, advice, sizeof(advice)));
}

// What a borrow a seam ends is of, as the reader would say it: what the caller
// lent through a parameter, what a lock's guard holds the lock for (the guard
// a borrow through a lock permission reads through), a temporary, or a place
static char *loanSeamOf(uint32_t id, char *buf, size_t size) {
    Loan *loan = &loans[id];
    VarDclNode *root = pathVars[loan->place.var].var;
    INode *roottype = root->vtype ? itypeGetTypeDcl(root->vtype) : NULL;
    char srcname[128];
    if (loan->kind == LoanCaller)
        snprintf(buf, size, "of what the caller lent through '%s'", &root->namesym->namestr);
    else if (!loan->place.deref && roottype && roottype->tag == RefTag && permHeldKind(((RefNode *)roottype)->perm))
        snprintf(buf, size, "through the lock taken at %u:%u", root->linenbr, loanColumn((INode *)root));
    else if (loanTempKind(&loan->place) != LoanTempNone)
        snprintf(buf, size, "of %s", loanSourceName(&loan->place, srcname, sizeof(srcname)));
    else
        snprintf(buf, size, "of '%s'", loanSourceName(&loan->place, srcname, sizeof(srcname)));
    return buf;
}

// Where a holder holds the borrow through the result of a call to a function whose
// signature names no lifetime, the sentence that says so, and that a lifetime
// name separates them; else nothing
static char *loanTieNote(Loan *loan, VarDclNode *holder, char *buf, size_t size) {
    char sig[400];
    buf[0] = '\0';
    if (loan->tiedfn == NULL || !flowPathSigText(loan->tiedfn, sig, sizeof(sig)))
        return buf;
    char who[140];
    if (holder)
        snprintf(who, sizeof(who), "'%s' holds it", &holder->namesym->namestr);
    else
        snprintf(who, sizeof(who), "The value being made carries it");
    snprintf(buf, size,
        " %s through the result of '%s', whose signature names no lifetime and so ties its result to every borrow it takes. Naming a lifetime on the parameter the result comes from, and none on the others, would separate them.",
        who, sig);
    return buf;
}

// Where a call could store the borrow only through a closure's capture, a note
// at the literal naming it and saying how to take it out of the question
static void loanStoreNote(uint32_t id) {
    Loan *loan = &loans[id];
    ClosureCap *cap = loan->storecap;
    if (loan->storeclo == NULL || cap == NULL)
        return;
    char srcname[128];
    loanSourceName(&loan->place, srcname, sizeof(srcname));
    char *name = &cap->dcl->namesym->namestr;
    char *fnname = loan->storefn ? &loan->storefn->namestr : "the function called";
    if (cap->state)
        errorMsgNode((INode *)loan->storeclo->lit, Uncounted,
            "... the closure written here keeps a borrow in its state entry '%s', and by their types '%s' could leave a borrow of '%s' there. Keep a copy of the value in the closure, not a borrow of it ('[scale]', not '[s = &scale]').",
            name, fnname, srcname);
    else
        errorMsgNode((INode *)loan->storeclo->lit, Uncounted,
            "... the closure written here holds a borrow of '%s', which itself holds borrows, and by their types '%s' could leave a borrow of '%s' in it. Give the closure its own copy of what it reads, as a state entry ('[v = *%s]'): listing '%s' alone copies its borrows too.",
            name, fnname, srcname, name, name);
}

// A use of a holder is a node naming it, or, where its value dies with a
// finalizer that may read what it holds, its declaration (pwHolderDies)
static void loanReportMsg(Pending *pend, INode *usenode);

static void loanReport(Pending *pend, INode *usenode) {
    loanReportMsg(pend, usenode);
    loanStoreNote(pend->loan);
}

static void loanReportMsg(Pending *pend, INode *usenode) {
    Loan *loan = &loans[pend->loan];
    char srcname[128];
    char where[160];
    char used[160];
    char tie[640];
    loanSourceName(&loan->place, srcname, sizeof(srcname));
    loanWhere(loan, where, sizeof(where));
    VarDclNode *holder = pathVars[pend->holder].var;
    loanUsedText(pend, usenode, used, sizeof(used));
    char *mutably = loan->writes ? " mutably" : "";
    // The holder is the stand-in for one side of a swap, which has no name
    if (pathVars[pend->holder].swapped) {
        errorMsgNode(pend->access, ErrorFrozen,
            "'%s' is borrowed%s (%s) to reach one side of this swap, before the other side is made. It may not be %s while the other side is made, or the swap would reach what is no longer there. Make the other side's index first, into a local of its own ('let i = ...; a <-> x[i]').",
            srcname, mutably, where, loanAttempt(pend->kind));
        return;
    }
    // The holder is the stand-in for the place an index picks from, which has no name
    if (pathVars[pend->holder].indexed) {
        errorMsgNode(pend->access, ErrorFrozen,
            "'%s' is borrowed%s (%s) to reach the place an index picks from, before the index is made. It may not be %s in the index, or the place would be reached through what is no longer there. Make the index first, into a local of its own ('let i = ...; x[i]').",
            srcname, mutably, where, loanAttempt(pend->kind));
        return;
    }
    // A borrow a 'yield' handed to the caller, who may keep it as long as the
    // generator lives
    if (pend->holder == yieldHolder) {
        // What the generator was lent is reached through its own 'self', which
        // the body never names: say what it is, not the hidden name
        char of[160];
        if (loan->place.deref && pathVars[loan->place.var].var->namesym == selfName)
            snprintf(of, sizeof(of), "what the generator was lent");
        else
            snprintf(of, sizeof(of), "'%s'", srcname);
        errorMsgNode(pend->access, ErrorFrozen,
            "A 'yield' handed the generator's caller a%s borrow of %s (made %s). The caller may keep it for as long as the generator lives, so %s may not be %s after that: yield a copy, or yield the borrow only once the generator has done changing it.",
            loan->writes ? " mutable" : "", of, where, of, loanAttempt(pend->kind));
        return;
    }
    // A generator's seam keeps what the generator was lent and not its own
    // ground: a borrow of one of its locals, or of the parameters it holds by
    // value, ends there
    if (pend->kind == AccessYield) {
        char of[200];
        // A parameter held by value is a field of the generator, reached through 'self'
        Place *place = &loan->place;
        if (!place->far && place->deref && place->nsteps > 0 && !(place->steps[0] & 3)
            && pathVars[place->var].var->namesym == selfName)
            snprintf(of, sizeof(of), "of the parameter '%s'", &((Name *)place->steps[0])->namestr);
        else
            loanSeamOf(pend->loan, of, sizeof(of));
        errorMsgNode(pend->access, ErrorFrozen,
            "The borrow '%s' holds %s (made %s) cannot last across this 'yield': a generator's own local, and a parameter it holds by value, are in the generator, which moves between the calls that resume it. Borrow what the generator was lent, a reference it takes, or copy the value; '%s' is used again %s.",
            &holder->namesym->namestr, of, where,
            &holder->namesym->namestr, used);
        return;
    }
    // A seam ends the borrow itself, whatever its source, as a scope's end
    // ends the borrows of what it declared: the ordinary diagnostic, at the
    // seam as where the borrow ended
    if (pend->kind == AccessSeam) {
        char of[200];
        // The value an 'await each' walks is held in a variable no source names:
        // say what it is, and what it borrows
        if (holder->namesym == anonName) {
            errorMsgNode(pend->access, ErrorFrozen,
                "The borrow %s (made %s) that the value being walked holds ends at this 'await', where the method returns to its actor's dispatcher to wait, and the walk uses it again %s. A generator that holds a borrow cannot be walked past an 'await': give it values it owns.%s",
                loanSeamOf(pend->loan, of, sizeof(of)), where, used,
                loanIsThreadLocal(pend->loan) ? loanThreadLocalWhy : "");
            return;
        }
        errorMsgNode(pend->access, ErrorFrozen,
            "The borrow '%s' holds %s (made %s) ends at this 'await', where the method returns to its actor's dispatcher to wait, and '%s' is used again %s.%s",
            &holder->namesym->namestr, loanSeamOf(pend->loan, of, sizeof(of)), where,
            &holder->namesym->namestr, used, loanIsThreadLocal(pend->loan) ? loanThreadLocalWhy : "");
        return;
    }
    loanTieNote(loan, holder, tie, sizeof(tie));
    int temp = loanTempKind(&loan->place);
    if (pend->kind == AccessEnd && temp == LoanTempStatement) {
        errorMsgNode(pend->access, ErrorFrozen,
            "The temporary made here ends with its statement while '%s' still holds a borrow of it (made %s), used again %s. A temporary lasts to the end of its block only where a variable's initializer borrows it ('let r = &make();'); keep it in a variable first.%s",
            &holder->namesym->namestr, where, used, tie);
        return;
    }
    if (pend->kind == AccessEnd && temp == LoanTempBlock) {
        errorMsgNode(pend->access, ErrorFrozen,
            "The temporary made here, kept to the end of its block, goes out of scope while '%s' still holds a borrow of it (made %s), used again %s.%s",
            &holder->namesym->namestr, where, used, tie);
        return;
    }
    if (pend->kind == AccessEnd) {
        errorMsgNode(pend->access, ErrorFrozen,
            "'%s', declared here, goes out of scope while '%s' still holds a borrow of it (made %s), used again %s.%s",
            srcname, &holder->namesym->namestr, where, used, tie);
        return;
    }
    errorMsgNode(pend->access, ErrorFrozen,
        "'%s' is borrowed%s (%s), and that borrow is used again %s. It may not be %s until after that last use.%s",
        srcname, mutably, where, used, loanAttempt(pend->kind), tie);
}

static void loanChosenReport(INode *node, char *what, uint32_t la, uint32_t lb);

static void loanShapeReport(Pending *pend, INode *usenode);

// A pending change of shape or variant meets its use: one error per call or store
static void loanShapeFire(Pending *pend, INode *usenode) {
    pend->fired = 1;
    if (mapGet(pend->access, 0, 1))
        return;
    mapPut(pend->access, 0, 1, 1);
    loanShapeReport(pend, usenode);
}

// A pending conflict of an access meets its use
static void loanAccessFire(Pending *pend, INode *usenode) {
    pend->fired = 1;
    // A candidate for its variable's last use is not, with a borrow of the
    // variable used after it: it stays a copy (flowpath.c, pwCandidate)
    if (pend->kind == AccessMove && pathCandFailAccess(pend->access))
        return;
    // One error per access, however many borrows it conflicts with
    if (mapGet(pend->access, 0, 1))
        return;
    mapPut(pend->access, 0, 1, 1);
    loanReport(pend, usenode);
}

void loanUseCompound(uint32_t var, INode *usenode) {
    PathSet *pending = pathVars[var].pending;
    for (uint32_t i = 0; pending && i < pending->cnt; ++i) {
        Pending *pend = &pendings[pending->ids[i]];
        if (pend->fired)
            continue;
        if (pend->kind == PendingShape)
            loanShapeFire(pend, usenode);
        else if (pend->kind == AccessMove || (pend->kind == AccessReplace && pathVars[var].compound == 1))
            loanAccessFire(pend, usenode);
    }
}

void loanUse(uint32_t var, INode *usenode) {
    PathSet *pending = pathVars[var].pending;
    if (pending == NULL)
        return;
    for (uint32_t i = 0; i < pending->cnt; ++i) {
        Pending *pend = &pendings[pending->ids[i]];
        if (pend->fired)
            continue;
        if (pend->kind == PendingSeamLive) {
            pend->fired = 1;
            pathSeamLive(pend->access, pend->holder);
            continue;
        }
        if (pend->kind == PendingLockLive) {
            pend->fired = 1;
            continue;
        }
        if (pend->kind == PendingChosen) {
            pend->fired = 1;
            char what[160];
            snprintf(what, sizeof(what), usenode->tag == VarDclTag ? "'%s', finalized as it dies,"
                : "'%s', used here,", &pathVars[var].var->namesym->namestr);
            loanChosenReport(usenode, what, pend->loan, pend->other);
            continue;
        }
        if (pend->kind == PendingShape) {
            loanShapeFire(pend, usenode);
            continue;
        }
        // The place an index picks from is only reached after the index: what the index
        // read, or borrowed to read, leaves it where it was (pwIndexStandIn)
        if (pathVars[var].indexed && (pend->kind < AccessBorrowMut || pend->kind == AccessBorrowOpaq))
            continue;
        loanAccessFire(pend, usenode);
    }
}

void loanHandedBack(uint32_t var, PathSet *handed, INode *exit) {
    PathSet *pending = pathVars[var].pending;
    handedBackBy = pathVars[var].var;
    for (uint32_t i = 0; pending && i < pending->cnt; ++i) {
        Pending *pend = &pendings[pending->ids[i]];
        // A seam ends a borrow of the generator's own ground, which the caller
        // never reads; the marks that report nothing are no conflict
        if (pend->fired || pend->kind == PendingSeamLive || pend->kind == PendingLockLive
            || pend->kind == PendingChosen || pend->kind == AccessSeam || pend->kind == AccessYield
            || !pathSetHasLoan(handed, pend->loan))
            continue;
        if (pend->kind == PendingShape)
            loanShapeFire(pend, exit);
        else
            loanAccessFire(pend, exit);
    }
    handedBackBy = NULL;
}

// Where the use of a holder is not one the body makes (loanHandedBack): the
// parameter the caller reads it through, and the words for the report
static void loanUsedText(Pending *pend, INode *usenode, char *used, size_t size) {
    VarDclNode *holder = pathVars[pend->holder].var;
    if (handedBackBy)
        snprintf(used, size, "by the caller, which reads '%s' after this function gives it back at %u:%u",
            &handedBackBy->namesym->namestr, usenode->linenbr, loanColumn(usenode));
    else if (usenode->tag == VarDclTag)
        snprintf(used, size, "when '%s''s value is finalized", &holder->namesym->namestr);
    else
        snprintf(used, size, "at %u:%u", usenode->linenbr, loanColumn(usenode));
}

void loanReturnedBy(uint32_t loan, Name *method) {
    if (loans[loan].by == NULL)
        loans[loan].by = method;
}

void loanStoreBy(uint32_t loan, ClosureInfo *clo, ClosureCap *cap, Name *fn) {
    loans[loan].storeclo = clo;
    loans[loan].storecap = cap;
    loans[loan].storefn = fn;
}

void loanTiedBy(uint32_t loan, FnDclNode *fn) {
    if (loans[loan].tiedfn == NULL)
        loans[loan].tiedfn = fn;
}

void loanTiedAt(PathSet *set, INode *site, FnDclNode *fn) {
    if (set == NULL)
        return;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        uint32_t id = loanOf(set->ids[i]);
        if (id < nloans && loans[id].site == site)
            loanTiedBy(id, fn);
    }
}

// A loan of a place reached through a shared path, which the borrow it made
// carried out of a call, freezes that place as a local's loan does against a
// change: a read-only borrow lets it be read but not written or borrowed
// mutably. A borrow that writes stays an alias loan, as the same borrow of a
// 'uni' place is: the place stays readable, lendable and writable, and a change
// of its shape through any name is for the shape check, which the caller marks
// the loan for (pwShapeLent); where it cannot, loanFreezeWritable freezes it
void loanFreezeShared(uint32_t loan) {
    if (loans[loan].kind == LoanAlias && !loans[loan].writes)
        loans[loan].kind = LoanShared;
}

// The loan that writes, which the shape check does not follow: the place is
// frozen against everything, as a local's exclusive loan froze it
void loanFreezeWritable(uint32_t loan) {
    if (loans[loan].kind == LoanAlias && loans[loan].writes) {
        loans[loan].kind = LoanExcl;
        loans[loan].frozen = 1;
    }
}

// *********************
// Loans in flight: those an operand of a call or a literal carries, walked and
// waiting for the call to be made or the value to be built. That value is
// certainly used, so an access conflicting with one is reported at once
// rather than left pending. A method receiver's mutable borrow is two-phase
// (Rust's RFC 2025): reserved while the arguments are walked, it meets their
// accesses as a read-only borrow would, so 'v.push(v.len())' compiles, and it
// is activated at the call, where it must not conflict with what the other
// arguments carry.
//
// Such a value is held by no variable, so what a later operand stores into a
// variable it borrows is given to it here (pwLentGains), and its builder takes
// that back when it is built (loanFlightGained).
// *********************

typedef struct {
    PathSet *loans;     // what an access is checked against, or NULL (loanFlightPushHeld)
    PathSet *held;      // what the value holds
    PathSet *gained;    // what later stores gave it, or NULL
    uint32_t reserved;  // a two-phase receiver's own loan among them, or 0
    INode *operand;     // the operand, where its pusher named it, or NULL
} Flight;

static Flight *flights = NULL;
static uint32_t flightcap = 0;

uint32_t loanFlightMark() {
    return nflights;
}

static uint32_t loanFlightAdd(PathSet *loans, PathSet *held, uint32_t reserved, INode *operand) {
    if (nflights == flightcap)
        flights = (Flight *)pathGrow(flights, &flightcap, sizeof(Flight));
    flights[nflights].loans = loans;
    flights[nflights].held = held;
    flights[nflights].gained = NULL;
    flights[nflights].reserved = reserved;
    flights[nflights].operand = operand;
    return nflights++;
}

uint32_t loanFlightPushOf(PathSet *carried, uint32_t reserved, INode *operand) {
    return carried ? loanFlightAdd(carried, carried, reserved, operand) : LoanNoFlight;
}

uint32_t loanFlightPushHeld(PathSet *held, INode *operand) {
    return held ? loanFlightAdd(NULL, held, 0, operand) : LoanNoFlight;
}

PathSet *loanFlightHeld(uint32_t flight) {
    return flights[flight].held;
}

INode *loanFlightOperand(uint32_t flight) {
    return flights[flight].operand;
}

void loanFlightGain(uint32_t flight, PathSet *gain) {
    Flight *f = &flights[flight];
    f->held = pathSetUnion(f->held, gain);
    f->loans = f->loans ? pathSetUnion(f->loans, gain) : gain;
    f->gained = f->gained ? pathSetUnion(f->gained, gain) : gain;
}

PathSet *loanFlightGained(uint32_t flight) {
    return flight == LoanNoFlight ? NULL : flights[flight].gained;
}

void loanFlightPush(PathSet *carried, uint32_t reserved) {
    loanFlightPushOf(carried, reserved, NULL);
}

void loanFlightPop(uint32_t mark) {
    nflights = mark;
}

// Does an operand walked and waiting for its call carry a loan rooted at 'root'?
int loanFlightRootedAt(uint32_t root) {
    for (uint32_t f = 0; f < nflights; ++f) {
        if (loanSetRootedAt(flights[f].loans, root))
            return 1;
    }
    return 0;
}

// Report once at 'node', unless something there is reported already
static int loanReportOnce(INode *node) {
    if (mapGet(node, 0, 1))
        return 0;
    mapPut(node, 0, 1, 1);
    return 1;
}

// Does this set entry say where a reference holding it points: at a variable's
// own storage, borrowed so as to write it ('r = &mut s')? A borrow it holds
// made through another reference does not, nor one that only keeps its source
// alive or is reached by a shared path, as what an arena lends is
static int loanPointsAt(uint32_t entry) {
    Loan *loan = &loans[loanOf(entry)];
    return !(entry & LoanFar) && loan->kind != LoanCaller && loan->writes && !loan->place.deref
        && !loan->place.shared;
}

// A loan, of those 'var' holds now, of a place within 'part' that lending 'part'
// as 'access' conflicts with, or 0. A loan the shape check follows (an alias loan
// of a view into a collection, an owner or a variant) is left to it: it asks each
// call and store, whoever makes them. A far loan is of what a borrowed reference
// read out of the part points at, which the part does not own. A loan made
// through a reference ('r.held = r.buf.view()' for 'r = &mut s') is of the place
// that reference borrows
static uint32_t loanHeldWithin(uint32_t var, Place *part, int access) {
    PathSet *holds = pathVars[var].holds;
    for (uint32_t i = 0; holds && i < holds->cnt; ++i) {
        uint32_t id = loanOf(holds->ids[i]);
        Loan *loan = &loans[id];
        Place *at = &loan->place;
        // (what a reference read from a part of the root points at, 'referent'
        // NULL, is somewhere else, as what a far loan is of is)
        if (loan->kind == LoanCaller || at->far || (at->deref && at->referent == NULL)
            || (loan->kind == LoanAlias && (loan->shapecont || loan->lazycont || loan->refcont))
            || !loanConflicts(access, loan, part))
            continue;
        if (at->var == part->var && at->deref == part->deref && part->nsteps <= at->nsteps && placeOverlaps(part, at))
            return id;
        PathSet *way = at->deref && !part->deref ? loan->way : NULL;
        for (uint32_t w = 0; way && w < way->cnt; ++w) {
            Loan *to = &loans[loanOf(way->ids[w])];
            if (!loanPointsAt(way->ids[w]) || to->place.var != part->var)
                continue;
            // The path past the reference is past the place it borrows
            Place whole = to->place;
            for (uint8_t s = 0; s < at->nsteps && whole.nsteps < PlaceMaxSteps; ++s)
                whole.steps[whole.nsteps++] = at->steps[s];
            if (part->nsteps <= whole.nsteps && placeOverlaps(part, &whole))
                return id;
        }
    }
    return 0;
}

// A value that holds a borrow of a part of itself ('s.held = s.buf.view()'),
// lent so that it may be written ('&mut s', a '&mut self' receiver): whoever
// has the reference may replace what is borrowed and then read the borrow, by a
// path no use of the holder's name shows. So the lend itself is the error. The
// part lent must contain what is borrowed: 'pl', or, where 'pl' is what a
// reference points at ('r.m()'), the place that reference borrows
void loanSelfLent(INode *site, Place *pl, int access) {
    // What a borrow field points at ('*s.out') is not part of the value
    if (pl->deref && (pl->far || pl->referent == NULL))
        return;
    uint32_t id = loanHeldWithin(pl->var, pl, access);
    PathSet *way = pl->deref ? pathVars[pl->var].holds : NULL;
    for (uint32_t w = 0; id == 0 && way && w < way->cnt; ++w) {
        Loan *to = &loans[loanOf(way->ids[w])];
        if (!loanPointsAt(way->ids[w]) || to->place.var == pl->var)
            continue;
        Place whole = to->place;
        for (uint8_t s = 0; s < pl->nsteps && whole.nsteps < PlaceMaxSteps; ++s)
            whole.steps[whole.nsteps++] = pl->steps[s];
        id = loanHeldWithin(whole.var, &whole, access);
    }
    if (id == 0 || !loanReportOnce(site))
        return;
    Loan *loan = &loans[id];
    char borrowed[160];
    char lent[160];
    char where[160];
    loanPlaceName(&loan->place, borrowed, sizeof(borrowed));
    loanPlaceName(pl, lent, sizeof(lent));
    loanWhere(loan, where, sizeof(where));
    errorMsgNode(site, ErrorFrozen,
        "'%s' holds a borrow of its own '%s' (made %s), so it may not be %s here: whoever it is lent to could replace what is borrowed and then use the borrow still held. Storing over the field that holds the borrow does not end it; storing over all of the value does. Keep the borrow in a local of its own, or keep an index or offset instead.",
        lent, borrowed, where, loanAttempt(access));
}

// A value that holds a borrow of a part of itself ('s.held = s.buf.view()'),
// moved to a new holder (a binding, a by-value argument, a store or push): the
// borrow came along, but a loan is asked by the name of the place it is made
// of, so nothing ties it to the new holder's own storage any more, and the new
// holder may replace what is borrowed and read the borrow. The move itself is
// the error. 'pl' is the place moved, and it must contain what is borrowed
void loanSelfMoved(INode *site, Place *pl) {
    if (pl->deref)
        return;
    uint32_t id = loanHeldWithin(pl->var, pl, AccessMove);
    if (id == 0 || !loanReportOnce(site))
        return;
    Loan *loan = &loans[id];
    char borrowed[160];
    char moved[160];
    char where[160];
    loanPlaceName(&loan->place, borrowed, sizeof(borrowed));
    loanPlaceName(pl, moved, sizeof(moved));
    loanWhere(loan, where, sizeof(where));
    errorMsgNode(site, ErrorFrozen,
        "'%s' holds a borrow of its own '%s' (made %s), so it may not be moved here: the borrow would go with it but point at the place it left, and the new holder could replace what is borrowed and then use the borrow still held. Keep the borrow in a local of its own, or keep an index or offset instead.",
        moved, borrowed, where);
}

// Is this loan the one the read-only borrow '&p' written as the operand made?
static int loanFlightOwnRo(INode *operand, uint32_t id) {
    for (;;) {
        // The borrow itself, or an owner lent as a borrow (pwOwnedLent): a recast
        if (loanAt(operand) == id) {
            INode *type = isExpNode(operand) ? iexpGetTypeDcl(operand) : NULL;
            return (operand->tag == BorrowTag || operand->tag == CastTag) && type
                && (type->tag == RefTag || type->tag == VirtRefTag)
                && loanBorrowAccess(((RefNode *)type)->perm) == AccessBorrow;
        }
        if (operand->tag != CastTag || (operand->flags & FlagConvert))
            return 0;
        operand = ((CastNode *)operand)->exp;
    }
}

void loanFlightAccess(Place *pl, int access, INode *node) {
    int met = 0;
    for (uint32_t f = 0; f < nflights; ++f) {
        PathSet *set = flights[f].loans;
        for (uint32_t i = 0; set && i < set->cnt; ++i) {
            uint32_t id = loanOf(set->ids[i]);
            Loan *loan = &loans[id];
            if (loan->place.var != pl->var || loan->place.deref != pl->deref
                    || (accessSkipsViews && loanShapeMayMark(id)))
                continue;
            // A reserved receiver meets them as a read-only borrow would, until the call
            int inner = loan->kind == LoanAlias && loanInnerChange(loan, access, node);
            uint8_t kind = id == flights[f].reserved && (loan->kind == LoanExcl || loan->uniq) ? LoanShared
                : inner ? LoanExcl : loan->kind;
            // A 'mut' borrow of a place reached as 'uni' lets a read, a borrow, another 'mut'
            // borrow and a write through, as one of a shared path does; it is one of several
            // names for the source from then on (loanAliasMet)
            if (loan->uniq && loan->kind == LoanAlias && loanAliasLets(access) && !inner) {
                uint8_t as = id == flights[f].reserved ? LoanShared : LoanExcl;
                if (loanConflictsAs(access, as, loan, pl) && placeOverlaps(&loan->place, pl)) {
                    loan->aliased = 1;
                    met = 1;
                }
                continue;
            }
            if (!loanConflictsAs(access, kind, loan, pl) || !placeOverlaps(&loan->place, pl))
                continue;
            // A read-only borrow written as an operand ('&w') beside a 'mut' borrow of part of
            // the same local in the same call ('step(&w, &mut w.entities[0])'): the callee takes
            // the first as a view others may change, so the local is shared for the call, as a
            // place reached through a 'mut' reference is
            if (access == AccessBorrowMut && loan->kind == LoanShared && flights[f].operand
                && loanFlightOwnRo(flights[f].operand, id)) {
                loan->kind = LoanAlias;
                met = 1;
                continue;
            }
            // A candidate for its variable's last use is not, with a borrow of the
            // variable carried by a call or value still being made: it stays a copy
            if (access == AccessMove && pathCandFailAccess(node))
                return;
            if (!loanReportOnce(node))
                return;
            char srcname[128];
            char where[160];
            loanSourceName(&loan->place, srcname, sizeof(srcname));
            loanWhere(loan, where, sizeof(where));
            int temp = loanTempKind(&loan->place);
            char tie[640];
            loanTieNote(loan, NULL, tie, sizeof(tie));
            if (access == AccessEnd && temp != LoanTempNone)
                errorMsgNode(node, ErrorFrozen,
                    "The temporary made here %s, while a value still being handed on carries a borrow of it (made %s).%s",
                    loanTempEnds(temp), where, tie);
            else
                errorMsgNode(node, ErrorFrozen,
                    "'%s' is borrowed%s (%s) for a call or value still being made, which uses that borrow. It may not be %s before then.%s",
                    srcname, loan->writes ? " mutably" : "", where, loanAttempt(access), tie);
            return;
        }
    }
    if (met)
        loanAliasMet(pl->var);
}

void loanFlightActivate(uint32_t mark, uint32_t receiver, int access, INode *node) {
    Loan *recv = &loans[receiver];
    int met = 0;
    for (uint32_t f = mark; f < nflights; ++f) {
        if (flights[f].reserved == receiver)
            continue;
        PathSet *set = flights[f].loans;
        for (uint32_t i = 0; set && i < set->cnt; ++i) {
            uint32_t id = loanOf(set->ids[i]);
            Loan *loan = &loans[id];
            if (id == receiver || loan->place.var != recv->place.var
                || loan->place.deref != recv->place.deref
                || !placeOverlaps(&loan->place, &recv->place))
                continue;
            // Another 'mut' borrow of the receiver's 'uni' source, carried by another argument,
            // is one more name for it (loanAliasMet), not a conflict
            if (loan->uniq && loan->kind == LoanAlias && loanAliasLets(access)) {
                if (loanConflictsAs(access, LoanExcl, loan, &recv->place)) {
                    loan->aliased = 1;
                    recv->aliased = 1;
                    met = 1;
                }
                continue;
            }
            if (!loanConflicts(access, loan, &recv->place))
                continue;
            // A read-only borrow written as another operand ('p.m(&p)'): the callee takes it as a
            // view others may change, beside the receiver's 'mut' borrow of the same local
            if (access == AccessBorrowMut && loan->kind == LoanShared && flights[f].operand
                && loanFlightOwnRo(flights[f].operand, id)) {
                loan->kind = LoanAlias;
                met = 1;
                continue;
            }
            if (!loanReportOnce(node))
                return;
            char srcname[128];
            char where[160];
            loanSourceName(&loan->place, srcname, sizeof(srcname));
            loanWhere(loan, where, sizeof(where));
            errorMsgNode(node, ErrorFrozen,
                "'%s' is borrowed%s (%s) by another argument of this call, which the call uses. It may not be %s as the call's receiver too.",
                srcname, loan->writes ? " mutably" : "", where, loanAttempt(access));
            return;
        }
    }
    if (met)
        loanAliasMet(recv->place.var);
}

// *********************
// Two arguments of one call
// A '&uni' reference is the only way to what it points at, and a callee's body is checked
// believing it, so one call is not handed a second way there that writes, or an '&imm' one
// beside a way that writes. What an argument carries says where it points (its near loans)
// and what lies further on (its far ones)
// *********************

// Is the loan 'id' of 'set' already placed by a reborrow in the set: one the variable
// that reborrow was made through holds
static int loanArgBehind(PathSet *set, uint32_t id) {
    for (uint32_t i = 0; i < set->cnt; ++i) {
        uint32_t m = loanOf(set->ids[i]);
        if (m != id && loans[m].kind != LoanCaller && loans[m].place.deref
                && pathSetHasLoan(pathVars[loans[m].place.var].holds, id))
            return 1;
    }
    return 0;
}

// The loan of entry 'i' of 'set', where it is in the part asked, near or far, and names
// a place of its own; else 0
static uint32_t loanArgPlaced(PathSet *set, uint32_t i, int far) {
    if (((set->ids[i] & LoanFar) != 0) != far)
        return 0;
    uint32_t id = loanOf(set->ids[i]);
    return loans[id].kind == LoanCaller || loanArgBehind(set, id) ? 0 : id;
}

// Are the two pointed apart past the loan 'common' that both carry: each borrows, from the
// variable holding it, and what they borrow there is different fields ('&uni p.a' beside
// '&uni p.b', or 'x' and 'y' holding those)
static int loanArgsApart(PathSet *a, PathSet *b, uint32_t common) {
    int apart = 0;
    for (uint32_t i = 0; i < a->cnt; ++i) {
        Loan *l = &loans[loanOf(a->ids[i])];
        if ((a->ids[i] & LoanFar) || l->kind == LoanCaller || !pathSetHasLoan(pathVars[l->place.var].holds, common))
            continue;
        for (uint32_t j = 0; j < b->cnt; ++j) {
            Loan *m = &loans[loanOf(b->ids[j])];
            // One loan both carry is what both were borrowed from, and says nothing here
            if ((b->ids[j] & LoanFar) || m == l || m->kind == LoanCaller || l->place.var != m->place.var
                    || l->place.deref != m->place.deref)
                continue;
            if (placeOverlaps(&l->place, &m->place))
                return 0;
            apart = 1;
        }
    }
    return apart;
}

// A loan both arguments carry, in the part of each asked, or 0. Two reborrows of
// different fields carry what they were both borrowed from and point at nothing in common;
// further on, where what a field holds is not told from another's, they are not told apart
static uint32_t loanArgsShare(PathSet *a, int afar, PathSet *b, int bfar) {
    for (uint32_t i = 0; i < a->cnt; ++i) {
        if (((a->ids[i] & LoanFar) != 0) != afar)
            continue;
        uint32_t common = loanOf(a->ids[i]);
        for (uint32_t j = 0; j < b->cnt; ++j) {
            if (((b->ids[j] & LoanFar) != 0) != bfar || loanOf(b->ids[j]) != common)
                continue;
            if (afar || bfar || !loanArgsApart(a, b, common))
                return common;
        }
    }
    return 0;
}

// A loan of 'b' made through a 'uni' reference at a place 'a' points at: '&mut *r'
// beside '&mut r'. Where 'b' holds ways its type does not show ('bfar': a closure's captures,
// a struct's field), a loan it carries further on counts too (row 1059)
static uint32_t loanArgsThrough(PathSet *a, PathSet *b, int bfar) {
    for (uint32_t i = 0; i < a->cnt; ++i) {
        uint32_t l = loanArgPlaced(a, i, 0);
        if (!l || loans[l].place.deref)
            continue;
        for (uint32_t j = 0; j < b->cnt; ++j) {
            uint32_t m = loanArgPlaced(b, j, 0);
            if (!m && bfar)
                m = loanArgPlaced(b, j, 1);
            if (m && loans[m].place.deref && !loans[m].place.shared && loans[m].place.var == loans[l].place.var)
                return m;
            // A reborrow made through a holder ('&mut *w.m', 'w' a struct, a 'Rc[mut]' or a list
            // element holding '&mut *r') points where the holder's own borrows do: those are the way
            // it holds, which 'loanArgBehind' set aside as placed by the reborrow (row 1252)
            if (m && bfar && loans[m].place.deref && loans[m].place.var && loans[m].kind != LoanCaller) {
                PathSet *kept = pathVars[loans[m].place.var].holds;
                for (uint32_t k = 0; kept && k < kept->cnt; ++k) {
                    uint32_t root = loanOf(kept->ids[k]);
                    Loan *rl = &loans[root];
                    if (rl->kind != LoanCaller && !rl->clone && rl->site && rl->site->tag == BorrowTag && rl->place.deref
                            && !rl->place.shared && rl->place.var == loans[l].place.var)
                        return root;
                }
            }
        }
    }
    return 0;
}

// Do the two point at the same places: two ways to one reference, not a second way past it
static int loanArgsSameWay(PathSet *a, PathSet *b) {
    int placed = 0;
    for (int turn = 0; turn < 2; ++turn) {
        PathSet *from = turn ? b : a;
        PathSet *in = turn ? a : b;
        for (uint32_t i = 0; i < from->cnt; ++i) {
            uint32_t l = loanArgPlaced(from, i, 0);
            if (!l)
                continue;
            placed = 1;
            Place *p = &loans[l].place;
            uint32_t j = 0;
            for (; j < in->cnt; ++j) {
                uint32_t m = loanArgPlaced(in, j, 0);
                if (!m)
                    continue;
                Place *q = &loans[m].place;
                if (p->var == q->var && p->deref == q->deref && p->far == q->far && p->nsteps == q->nsteps
                        && memcmp(p->steps, q->steps, p->nsteps * sizeof(p->steps[0])) == 0)
                    break;
            }
            if (j == in->cnt)
                return 0;
        }
    }
    if (placed)
        return 1;
    // Neither borrows a place here ('g(a, a)' of a parameter): the same loans of the caller's
    for (uint32_t i = 0; i < a->cnt; ++i) {
        if (!(a->ids[i] & LoanFar) && !pathSetHasLoan(b, loanOf(a->ids[i])))
            return 0;
    }
    return 1;
}

// The loan that gives 'b' a second way to what 'a' holds or reaches as 'uni', or 0
// The way one loan, held in a closure's captures or a struct's fields, gives its holder
// (PwWays), by the loan and not by the holder's type, which cannot say. A closure's own
// borrow of a variable holding a '&uni' is a way to what that points at ('&mut r' by another
// name); a reborrow through a reference gives the way it was made with (row 1059)
static int loanHeldWay(uint32_t id) {
    Loan *l = &loans[id];
    int ways = 0;
    if (l->kind == LoanCaller || l->clone || l->site == NULL || l->site->tag != BorrowTag)
        return 0;
    if (l->writes)
        ways = PwWayWrites;
    else if (l->imm)
        ways = PwWayImm;
    if (l->place.deref && ways)
        ways |= PwWayHolds;
    if (loanCaptured(id) && !l->place.deref && l->place.nsteps == 0 && l->place.var
            && pathVars[l->place.var].var && (pwTypeWays(pathVars[l->place.var].var->vtype) & (PwWayUni | PwWayBeyond)))
        ways |= PwWayWrites | PwWayBeyond | PwWayHolds;
    return ways;
}

// The ways the loans of 'set', the loans an argument carries, give it: for a borrowed reference
// ('refarg'), those it holds further on, since its own are what its type says
int loanArgHeld(PathSet *set, int refarg) {
    int ways = 0;
    if (set == NULL)
        return 0;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if (refarg && !(set->ids[i] & LoanFar))
            continue;
        uint32_t id = loanOf(set->ids[i]);
        if (!loanArgBehind(set, id))
            ways |= loanHeldWay(id);
    }
    return ways;
}

// Does one argument hold two ways to what a variable's '&uni' points at: its own borrow of the
// variable ('r', a closure's capture) and another borrow, through it ('&imm *r' held beside)? The
// callee may use both routes, and the caller cannot see that, so it is refused at the call
// ('anum' as loanArgsTwice's); reports and returns 1 if so (row 1059)
int loanArgHoldsTwo(PathSet *set, int refarg, INode *node, uint32_t anum) {
    if (set == NULL)
        return 0;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if (refarg && !(set->ids[i] & LoanFar))
            continue;
        uint32_t cap = loanOf(set->ids[i]);
        Loan *c = &loans[cap];
        if (!loanCaptured(cap) || c->place.deref || c->place.nsteps != 0 || c->place.var == 0 || !pathVars[c->place.var].var
                || !(pwTypeWays(pathVars[c->place.var].var->vtype) & (PwWayUni | PwWayBeyond)))
            continue;
        for (uint32_t j = 0; j < set->cnt; ++j) {
            if (refarg && !(set->ids[j] & LoanFar))
                continue;
            uint32_t id = loanOf(set->ids[j]);
            Loan *l = &loans[id];
            if (id == cap || l->kind == LoanCaller || l->clone || !l->place.deref || l->place.shared
                    || l->place.var != c->place.var || (!l->writes && !l->imm)
                    || pathSetHasLoan(pathVars[l->place.var].holds, id))
                continue;
            if (!loanReportOnce(node))
                return 1;
            char srcname[128];
            char where[160];
            char first[24];
            loanSourceName(&l->place, srcname, sizeof(srcname));
            loanWhere(l, where, sizeof(where));
            if (anum == LoanArgFn)
                snprintf(first, sizeof(first), "The function called");
            else if (anum)
                snprintf(first, sizeof(first), "Argument %u", anum);
            else
                snprintf(first, sizeof(first), "The receiver");
            errorMsgNode(node, ErrorFrozen,
                "%s of this call holds two ways to one value ('%s', borrowed %s): its own borrow of the variable that holds the '&uni' reference to it, and another borrow through that reference. A '&uni' reference promises to be the only way there, and the callee may use both. Hold one of them.",
                first, srcname, where);
            return 1;
        }
    }
    return 0;
}

static uint32_t loanArgsSecond(PathSet *a, int aholds, int abeyond, PathSet *b, int bbeyond) {
    uint32_t twice = 0;
    // The loans an argument carries may give it ways its type does not show (row 1059): they
    // reach through a variable only
    int aheld = abeyond & PwWayHolds;
    int bheld = bbeyond & PwWayHolds;
    abeyond &= PwWayBeyond;
    bbeyond &= PwWayBeyond;
    // What 'a' points at is its alone: 'b' may not point there, nor reach it further on
    // by another reference
    if (aholds) {
        twice = loanArgsShare(a, 0, b, 0);
        if (!twice && bbeyond && !loanArgsSameWay(a, b))
            twice = loanArgsShare(a, 0, b, 1);
    }
    // What a '&uni' that 'a' points at reaches is that reference's alone
    if (!twice && (abeyond || aheld)) {
        if (abeyond) {
            twice = loanArgsShare(a, 1, b, 0);
            if (!twice && bbeyond && !loanArgsSameWay(a, b))
                twice = loanArgsShare(a, 1, b, 1);
        }
        if (!twice)
            twice = loanArgsThrough(a, b, bheld);
    }
    return twice;
}

// The loan of 'set' placed on the local 'var' itself, the borrow the argument makes (0 if there is
// not exactly one), when everything else the set carries is only what 'var' holds: a struct's
// loans are one set for all its fields, so each argument made from a field carries those of
// every field. A loan of the caller's, or one 'var' holds, is that; a loan on 'var' it holds
// is a field borrowed into another field, and ends the excuse
static uint32_t loanArgOwn(PathSet *set, uint32_t var) {
    PathSet *holds = pathVars[var].holds;
    uint32_t own = 0;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        uint32_t id = loanOf(set->ids[i]);
        Loan *l = &loans[id];
        if (l->kind == LoanCaller)
            continue;
        if (l->place.var == var && !(set->ids[i] & LoanFar) && !pathSetHasLoan(holds, id)) {
            if (own || l->place.far)
                return 0;
            own = id;
        }
        else if (l->place.var == var || !pathSetHasLoan(holds, id))
            return 0;
    }
    return own;
}

// The field a borrow places: the first step of the path it borrows ('&mut t.x', '&mut t.x.n'), or
// where it is a dereference, of the path the reference was read from ('&mut *t.x'); 0 if it is
// of the whole local, or of no field ('&mut t[0]', '&mut *t'); 1 if it is of a place this does
// not follow
static uintptr_t loanPlaceField(Place *pl) {
    uintptr_t step = pl->deref ? pl->via : (pl->nsteps ? pl->steps[0] : 0);
    if ((step & 1) || (pl->deref && step == 0))
        return 1;
    return step;
}

// Are the two arguments borrows of different fields of one local that holds each '&uni' by value
// ('&mut t.x' beside '&mut *t.y'), or of the whole of it and a field with none ('&mut w' beside
// '&mut *w.m')? A field a '&uni' of the local is held in is the only way to what it points at,
// so a borrow of another field does not reach it, though both carry all that the local holds
// (row 1046). A local that holds a loan on itself (one field borrowed into another) is not so
static int loanArgsFields(PathSet *a, PathSet *b) {
    for (uint32_t i = 0; i < a->cnt; ++i) {
        uint32_t id = loanOf(a->ids[i]);
        Loan *l = &loans[id];
        uint32_t var = l->place.var;
        if ((a->ids[i] & LoanFar) || l->kind == LoanCaller || var == 0 || loans[id].place.far)
            continue;
        uint32_t ownb = loanArgOwn(b, var);
        uint32_t owna = ownb ? loanArgOwn(a, var) : 0;
        if (!owna)
            continue;
        Place *pa = &loans[owna].place;
        Place *pb = &loans[ownb].place;
        uintptr_t fa = loanPlaceField(pa);
        uintptr_t fb = loanPlaceField(pb);
        if (fa == 1 || fb == 1 || (fa == 0 && fb == 0))
            return 0;
        // The whole, beside a field it reads through: the whole by a borrow of it, the field by one past it
        if ((fa == 0 && (pa->deref || !pb->deref)) || (fb == 0 && (pb->deref || !pa->deref)))
            return 0;
        // A holder of a loan on a variable is the variable itself: self-borrow
        for (uint32_t k = 0; pathVars[var].holds && k < pathVars[var].holds->cnt; ++k) {
            Loan *h = &loans[loanOf(pathVars[var].holds->ids[k])];
            if (h->kind != LoanCaller && h->place.var == var)
                return 0;
        }
        return pwFieldsApart(var, fa, fb);
    }
    return 0;
}

int loanArgsTwice(PathSet *a, int aholds, int abeyond, PathSet *b, int bbeyond, int frozen, INode *node,
        uint32_t anum, uint32_t bnum) {
    if (a == NULL || b == NULL)
        return 0;
    if (loanArgsFields(a, b))
        return 0;
    uint32_t twice = loanArgsSecond(a, aholds, abeyond, b, bbeyond);
    if (!twice)
        return 0;
    if (!loanReportOnce(node))
        return 1;
    Loan *loan = &loans[twice];
    char srcname[128];
    char where[160];
    char first[24];
    char second[24];
    loanSourceName(&loan->place, srcname, sizeof(srcname));
    loanWhere(loan, where, sizeof(where));
    if (anum == LoanArgFn)
        snprintf(first, sizeof(first), "The function called");
    else if (anum)
        snprintf(first, sizeof(first), "Argument %u", anum);
    else
        snprintf(first, sizeof(first), "The receiver");
    if (bnum == LoanArgFn)
        snprintf(second, sizeof(second), "the function called");
    else if (bnum)
        snprintf(second, sizeof(second), "argument %u", bnum);
    else
        snprintf(second, sizeof(second), "the receiver");
    errorMsgNode(node, ErrorFrozen, frozen
        ? "%s and %s of this call are two ways to one value ('%s', borrowed %s): one may write it while the other, '&imm', promises it does not change, and one of them reaches it through a '&uni' reference, which promises to be the only way there. Hand the call one of them."
        : "%s and %s of this call are two writable ways to one value ('%s', borrowed %s), and one of them reaches it through a '&uni' reference, which promises to be the only way there. Hand the call one of them.",
        first, second, srcname, where);
    return 1;
}

// The near loan in 'set' whose path passes through a shared 'mut' owner (0 if none): the view an
// argument lends that a closure handed beside it may invalidate (row 1207)
uint32_t loanSharedView(PathSet *set) {
    for (uint32_t i = 0; set && i < set->cnt; ++i) {
        if (set->ids[i] & LoanFar)
            continue;
        uint32_t id = loanOf(set->ids[i]);
        if (loanThroughSharedOwner(id))
            return id;
    }
    return 0;
}

// The caller's half of the lifetime rule (row 1207): this call is handed a borrow through a shared
// 'mut' owner (argument 'vnum') and an erased closure not marked '+ ShapeKeeping' (argument 'cnum';
// 0 is the receiver), which may hold the owner and store over what the borrow is into while the
// callee holds the borrow. The callee sees only an ordinary borrow and a closure it calls; the
// caller sees both
void loanClosureArgReport(INode *node, uint32_t loan, uint32_t vnum, uint32_t cnum) {
    if (!loanReportOnce(node))
        return;
    Loan *l = &loans[loan];
    char srcname[128];
    char where[160];
    char first[24];
    char second[24];
    loanSourceName(&l->place, srcname, sizeof(srcname));
    loanWhere(l, where, sizeof(where));
    if (vnum)
        snprintf(first, sizeof(first), "Argument %u", vnum);
    else
        snprintf(first, sizeof(first), "The receiver");
    if (cnum)
        snprintf(second, sizeof(second), "argument %u", cnum);
    else
        snprintf(second, sizeof(second), "the receiver");
    errorMsgNode(node, ErrorShapeReshape,
        "%s of this call is a borrow of '%s' (made %s) that passes through a shared 'mut' owner, and %s is a closure not marked '+ ShapeKeeping', which may hold that owner and store over the value the borrow is into while the callee still holds the borrow. Mark the closure's type '+ ShapeKeeping' if it keeps the borrow valid, copy what the callee needs out of the owner before the call, or hand the call one of them.",
        first, srcname, where, second);
}

void loanSeamFlight(INode *seam) {
    for (uint32_t f = 0; f < nflights; ++f) {
        PathSet *set = flights[f].loans;
        for (uint32_t i = 0; set && i < set->cnt; ++i) {
            uint32_t id = loanOf(set->ids[i]);
            if (loanIsGlobal(id))
                continue;
            if (!loanReportOnce(seam))
                return;
            // A plain path is reached again after the seam (awaitReReached),
            // so what is in flight was made by a call or a temporary
            INode *operand = flights[f].operand;
            if (operand && !awaitIsPath(operand)) {
                awaitLeftCallMsg(operand, "This borrow");
                return;
            }
            char of[200];
            char where[160];
            loanWhere(&loans[id], where, sizeof(where));
            errorMsgNode(seam, ErrorFrozen,
                "A borrow %s (made %s) ends at this 'await', where the method returns to its actor's dispatcher to wait, and a call or value still being made around it uses that borrow after it.%s",
                loanSeamOf(id, of, sizeof(of)), where, loanIsThreadLocal(id) ? loanThreadLocalWhy : "");
            return;
        }
    }
}

// *********************
// GPU targets: a reference chosen at run time (flowloan.h)
// *********************

// Does 'set' hold the loan 'id' near?
static int loanHasNear(PathSet *set, uint32_t id) {
    if (set == NULL)
        return 0;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if (!(set->ids[i] & LoanFar) && loanOf(set->ids[i]) == id)
            return 1;
    }
    return 0;
}

// A near loan of 'a' that 'b' does not hold near, or 0
static uint32_t loanNearNotIn(PathSet *a, PathSet *b) {
    if (a == NULL)
        return 0;
    for (uint32_t i = 0; i < a->cnt; ++i) {
        if (!(a->ids[i] & LoanFar) && !loanHasNear(b, loanOf(a->ids[i])))
            return loanOf(a->ids[i]);
    }
    return 0;
}

// Any near loan of 'set', or 0
static uint32_t loanNearAny(PathSet *set) {
    if (set == NULL)
        return 0;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        if (!(set->ids[i] & LoanFar))
            return loanOf(set->ids[i]);
    }
    return 0;
}

int loanNearApart(PathSet *a, PathSet *b, uint32_t *la, uint32_t *lb) {
    uint32_t x = loanNearNotIn(a, b);
    uint32_t y = loanNearNotIn(b, a);
    if (x == 0 && y == 0)
        return 0;
    *la = x ? x : loanNearAny(a);
    *lb = y ? y : loanNearAny(b);
    return 1;
}

// The memory a loan's place is in, where the loan itself says: a local's
// (SPIR-V's Function storage class) or a global's (Private). What a caller
// lent, or what a reference points at, is in whatever memory its origin is.
enum LoanMemory {
    LoanMemUnknown,
    LoanMemLocal,
    LoanMemGlobal,
};
static int loanMemory(uint32_t id) {
    if (id == 0 || loans[id].kind == LoanCaller || loans[id].place.deref)
        return LoanMemUnknown;
    return loanVarIsGlobal(pathVars[loans[id].place.var].var) ? LoanMemGlobal : LoanMemLocal;
}

// Where a loan points, for the message: its variable, what kind it is, and
// the line and column of the borrow
static char *loanOrigin(uint32_t id, char *buf, size_t size) {
    if (id == 0) {
        snprintf(buf, size, "somewhere else");
        return buf;
    }
    Loan *loan = &loans[id];
    VarDclNode *var = pathVars[loan->place.var].var;
    if (loan->kind == LoanCaller) {
        snprintf(buf, size, "what the parameter '%s' points at (declared at %u:%u)", &var->namesym->namestr,
            var->linenbr, loanColumn((INode *)var));
        return buf;
    }
    char where[160];
    loanWhere(loan, where, sizeof(where));
    if (loanTempKind(&loan->place) != LoanTempNone) {
        char srcname[128];
        snprintf(buf, size, "%s (borrowed %s)", loanSourceName(&loan->place, srcname, sizeof(srcname)), where);
    }
    else if (loan->place.deref)
        snprintf(buf, size, "what '%s' points at (borrowed %s)", &var->namesym->namestr, where);
    else
        snprintf(buf, size, "%s '%s' (borrowed %s)", loanMemory(id) == LoanMemGlobal ? "the global" : "the local",
            &var->namesym->namestr, where);
    return buf;
}

// A refusal is held until code generation, which says what a kernel reaches
// (genlGpuCalls): the rule is for GPU code, the functions a kernel calls, and
// nothing is special about whose they are. It is reported at the choice's own
// line, before any backend runs. A compile that fails before generation reports
// what is not core's own (loanGpuHeldFlush with no walk).
typedef struct {
    FnDclNode *fn;
    INode *node;
    int code;
    char *msg;
} LoanGpuHeld;
static LoanGpuHeld *loanGpuHeld = NULL;
static uint32_t loanGpuHeldCnt = 0;
static uint32_t loanGpuHeldCap = 0;

static void loanGpuRefuse(INode *node, int code, const char *msg) {
    FnDclNode *fn = flowPathCurrentFn();
    if (fn == NULL) {
        errorMsgNode(node, code, "%s", msg);
        return;
    }
    if (loanGpuHeldCnt == loanGpuHeldCap) {
        loanGpuHeldCap = loanGpuHeldCap ? loanGpuHeldCap * 2 : 16;
        LoanGpuHeld *grown = (LoanGpuHeld *)memAllocBlk(loanGpuHeldCap * sizeof(LoanGpuHeld));
        if (loanGpuHeldCnt)
            memcpy(grown, loanGpuHeld, loanGpuHeldCnt * sizeof(LoanGpuHeld));
        loanGpuHeld = grown;
    }
    size_t len = strlen(msg) + 1;
    char *copy = (char *)memAllocBlk(len);
    memcpy(copy, msg, len);
    LoanGpuHeld *held = &loanGpuHeld[loanGpuHeldCnt++];
    held->fn = fn;
    held->node = node;
    held->code = code;
    held->msg = copy;
}

void loanGpuHeldFlush(int (*reached)(void *ctx, FnDclNode *fn), void *ctx) {
    for (uint32_t i = 0; i < loanGpuHeldCnt; ++i) {
        LoanGpuHeld *held = &loanGpuHeld[i];
        // With no walk to ask (the compile failed before generation), what is
        // not core's own is reported: nothing is lost to the failure, and core's
        // is not blamed on a program that has other errors
        if (reached ? reached(ctx, held->fn) : flowGpuRefuses(held->node))
            errorMsgNode(held->node, held->code, "%s", held->msg);
    }
    loanGpuHeldCnt = 0;
}

static void loanChosenReport(INode *node, char *what, uint32_t la, uint32_t lb) {
    if (!loanReportOnce(node))
        return;
    char a[320];
    char b[320];
    char msg[1400];
    int ka = loanMemory(la);
    int kb = loanMemory(lb);
    snprintf(msg, sizeof(msg),
        "On a GPU target a reference may not be chosen at run time, but %s may point at %s or at %s.%s Choose the index instead ('&buf[if c {i;} else {j;}]'), or the value ('if c {a;} else {b;}').",
        what, loanOrigin(la, a, sizeof(a)), loanOrigin(lb, b, sizeof(b)),
        ka && kb && ka != kb ? " These are two kinds of GPU memory, a local's and a global's, which no one pointer can reach." : "");
    loanGpuRefuse(node, ErrorGpuRefChoice, msg);
}

void loanChosen(INode *node, uint32_t la, uint32_t lb) {
    loanChosenReport(node, "this value", la, lb);
}

void loanIndexedRefs(INode *node) {
    if (!loanReportOnce(node))
        return;
    loanGpuRefuse(node, ErrorGpuRefIndexed,
        "On a GPU target an array whose elements hold references may be indexed only by a literal or a constant: a pointer cannot be kept in GPU memory, so the array must break into separate values. Index an array of the values instead.");
}

// Keyed by the holder's declaration and the two loans, bit 30 set on each:
// apart from a pending conflict's key, whose loan is never above LoanIdMask,
// and from a caller loan's and a report's, whose middle number is 0
uint32_t loanChosenPending(uint32_t holder, uint32_t la, uint32_t lb) {
    INode *key = (INode *)pathVars[holder].var;
    uint32_t a = 0x40000000u | la;
    uint32_t b = 0x40000000u | lb;
    uint32_t id = mapGet(key, a, b);
    if (id)
        return id;
    if (npendings >= pendingcap)
        pendings = (Pending *)pathGrow(pendings, &pendingcap, sizeof(Pending));
    id = npendings++;
    Pending *pend = &pendings[id];
    pend->access = key;
    pend->loan = la;
    pend->other = lb;
    pend->holder = holder;
    pend->kind = PendingChosen;
    pend->fired = 0;
    mapPut(key, a, b, id);
    return id;
}
// *********************
// Shape-changing values (reshape.h). A borrow into a collection that changes
// shape, reached through a shared path, is marked: the same name changing the
// collection is the loan's own freezing (loanFreezeShared), and a call that could
// change it through another name is asked of every call made while the loan is
// held (flowpath.c, pwShapeCall). A call met while a variable holds the loan is a
// pending conflict, fired by that variable's next use as an ordinary freezing
// conflict is; one met while the loan is in flight, or handed the borrow itself,
// is reported at once.
// *********************

static Place *loanShapePlace(Loan *l);

// Is any holder holding this loan now, or an operand carrying it in flight?
static int loanHeldNow(uint32_t id) {
    return loanHeldByHolder(id) || loanShapeInFlight(id);
}

// Does a 'mut' borrow of a place of this root variable, reached as 'uni', held now,
// leave the source with another name? A read-only loan of it then excludes no writer
static int loanAliasHeld(uint32_t root) {
    for (uint32_t id = pathVars[root].loans; id; id = loans[id].next) {
        if (loans[id].uniq && loans[id].aliased && loans[id].kind == LoanAlias && loanHeldNow(id))
            return 1;
    }
    return 0;
}

// A 'mut' borrow held now of the place 'pl', of a place that lies inside it, or, for a
// place reached through a reference ('&*r'), of the reference variable itself ('&mut r',
// through which '**m' stores), else 0. A borrow of a different field of the same variable
// is no name for it. 'met': only one that another name of its source has been used beside
static uint32_t loanMutOver(Place *pl, int met) {
    for (uint32_t id = pathVars[pl->var].loans; id; id = loans[id].next) {
        Loan *other = &loans[id];
        if (!other->uniq || (met && !other->aliased) || other->kind != LoanAlias)
            continue;
        if (other->place.deref == pl->deref ? !placeOverlaps(&other->place, pl)
                : other->place.deref > pl->deref)
            continue;
        if (loanHeldNow(id))
            return id;
    }
    return 0;
}

// A 'mut' borrow held now that reaches a place one of a set's near loans borrows
// read-only, or 0: asked of what a match's own '&' holds, whether what it borrows has
// another name that writes (flowpath.c, pwNarrowAliased)
uint32_t loanMutAliasOf(PathSet *holds) {
    if (holds == NULL)
        return 0;
    for (uint32_t i = 0; i < holds->cnt; ++i) {
        uint32_t entry = holds->ids[i];
        Loan *loan = &loans[loanOf(entry)];
        if ((entry & LoanFar) || loan->kind != LoanShared)
            continue;
        uint32_t id = loanMutOver(&loan->place, 1);
        if (id)
            return id;
    }
    return 0;
}

// For a name narrowed by a test or a store: the name is itself the other one, so a 'mut'
// borrow nothing has been used beside yet counts
uint32_t loanMutAliasAt(Place *pl) {
    return loanMutOver(pl, 0);
}

// The loan such a name holds beside the 'mut' borrow 'alias', made by the test or store
// 'site': read-only and freezing nothing, as of a place others may reach, but reached by
// the name and the borrows of it alone, as through a 'uni' reference. The caller marks it.
// 'repoint': the place is the reference variable the name is, which 'alias' borrows, so
// that what stores another reference over it is a change too
uint32_t loanNarrowName(INode *site, Place *pl, uint32_t alias, int repoint) {
    Place lent = *pl;
    lent.shared = 1;
    // (2: 1 keys the reports, loanReportOnce)
    uint32_t id = loanMakeKeyed(site, &lent, (INode *)roPerm, repoint ? 2 : 0);
    if (id) {
        loans[id].place.shared = 0;
        loans[id].aliasby = alias;
        loans[id].repoint = repoint ? 1 : 0;
    }
    return id;
}

int loanIsRepoint(uint32_t loan) {
    return loans[loan].repoint;
}

void loanShapeAliasBy(uint32_t loan, uint32_t alias) {
    loans[loan].aliasby = alias;
}

// Why another name could change what a marked loan points into, for a message
static char *loanShapeThrough(Loan *loan, char *buf, size_t size) {
    char where[160];
    if (loan->aliasby)
        snprintf(buf, size, "while the 'mut' borrow made %s can still change it",
            loanWhere(&loans[loan->aliasby], where, sizeof(where)));
    else
        snprintf(buf, size, "through a path other references share");
    return buf;
}

// What a refused change of variant says to do instead
static char *loanShapeNarrowAdvice(Loan *loan) {
    return loan->aliasby
        ? "Bind the payload by value, or do not use the 'mut' borrow while the narrowed reference is still to be used"
        : "Narrow a borrow of a local, an 'imm' or 'uni' reference, or the value";
}

// A borrow into a collection or enum that changes shape, through a source no other name
// reaches yet (a 'mut' borrow of a place reached as 'uni' that is the only one held, as
// the exclusive loan it always was): marked for the shape check, as its container's, if
// one does (loanAliasMet)
void loanShapeLazy(uint32_t loan, INode *container) {
    if (loans[loan].lazycont == NULL) {
        if (nlazyloans == lazyloancap)
            lazyloans = (uint32_t *)pathGrow(lazyloans, &lazyloancap, sizeof(uint32_t));
        lazyloans[nlazyloans++] = loan;
    }
    loans[loan].lazycont = container;
}

static void loanShapePromote() {
    for (uint32_t i = 0; i < nlazyloans; ++i) {
        uint32_t id = lazyloans[i];
        if (loans[id].shapecont == NULL && loanHeldNow(id))
            loanShapeMark(id, loans[id].lazycont);
    }
}

// As loanHoldsUniqMut, but not counting a borrow of a lock's guard (the hidden local a borrow
// through a lock permission reads through): while the lock is held no other holder reaches what
// the guard's borrow reads, as flowpath.c's pwWayWritten knows for a view through a shared path
static int loanHoldsUniqMutOffLock(PathSet *holds) {
    if (holds == NULL)
        return 0;
    for (uint32_t i = 0; i < holds->cnt; ++i) {
        Loan *h = &loans[loanOf(holds->ids[i])];
        if (!h->uniq && !h->frozen)
            continue;
        VarDclNode *var = pathVars[h->place.var].var;
        INode *type = var->vtype ? itypeGetTypeDcl(var->vtype) : NULL;
        if (!(holds->ids[i] & LoanFar) && type && type->tag == RefTag && permHeldKind(((RefNode *)type)->perm))
            continue;
        return 1;
    }
    return 0;
}

// A view through a reference, frozen rather than followed by the shape check -- through
// a 'uni' one, or a 'mut' one nothing else writes by yet -- is frozen against the name it
// was taken by alone. Once the reference has another name, a writable borrow of where it
// is held, the storage can be changed by a name the freezing does not see ('**m' for a
// view of '*r', '*r' for one of '**m'), so the view is marked for the shape check, which
// asks of every store and call that reaches it. A view through a 'uni' reference read
// through a 'mut' borrow of it has that name already and is marked now; any other when
// the variable is next lent (loanShapeRefLent). The freezing stays either way.
// 'container' is what the view is into
void loanShapeRefView(uint32_t loan, INode *container) {
    Loan *l = &loans[loan];
    if (!l->place.deref)
        return;
    // What the root held as the borrow was made (Loan.way), not what it holds now: an older view
    // can be reached once the root has been repointed or has left scope. The loan's own way, as
    // the root is its own place's (a narrowing loan's source has another root)
    PathSet *held = l->way;
    if (!l->place.shared && l->place.far && loanHoldsUniqMutOffLock(held)) {
        l->refway = 1;
        loanShapeMark(loan, container);
    }
    else
        l->refcont = container;
}

// Each view recorded among what a value carries: those it points at ('near')
void loanShapeRefViews(PathSet *holds, INode *container) {
    if (holds == NULL)
        return;
    for (uint32_t i = 0; i < holds->cnt; ++i) {
        if (!(holds->ids[i] & LoanFar) && loans[loanOf(holds->ids[i])].kind != LoanCaller)
            loanShapeRefView(loanOf(holds->ids[i]), container);
    }
}

// The variable 'var' is lent by a borrow that writes, of its own storage, which a
// reference in it may be: each view held through such a reference now has a second
// name for what it is into, and is marked
void loanShapeRefLent(uint32_t var) {
    for (uint32_t id = pathVars[var].loans; id; id = loans[id].next) {
        if (loans[id].refcont && loans[id].shapecont == NULL && loanHeldNow(id))
            loanShapeMark(id, loans[id].refcont);
    }
}

int loanAliasedAt(Place *pl) {
    return loanAliasHeld(pl->var);
}

int loanUniqAlias(uint32_t loan) {
    return loans[loan].uniq && loans[loan].kind == LoanAlias;
}

int loanIsAliased(uint32_t loan) {
    return loans[loan].uniq && loans[loan].aliased;
}

// Does a holder holding this set hold a 'mut' borrow of a 'uni' source, or one frozen as
// exclusive (loanFreezeWritable)?
int loanHoldsUniqMut(PathSet *holds) {
    if (holds == NULL)
        return 0;
    for (uint32_t i = 0; i < holds->cnt; ++i) {
        if (loans[loanOf(holds->ids[i])].uniq || loans[loanOf(holds->ids[i])].frozen)
            return 1;
    }
    return 0;
}

// Note where the collection a marked loan points into is: when the borrow was made of
// a local's storage, or through a reference holding only borrows of locals, those
// locals (the loan's roots); otherwise it is storage the function does not own
static void loanRootsAdd(Loan *l, uint32_t var) {
    for (uint8_t i = 0; i < l->nroots; ++i) {
        if (l->roots[i] == var)
            return;
    }
    if (l->nroots == 3)
        l->rootsext = 1;
    else
        l->roots[l->nroots++] = var;
}

static int loanRootsHas(Loan *l, uint32_t var) {
    for (uint8_t i = 0; i < l->nroots; ++i) {
        if (l->roots[i] == var)
            return 1;
    }
    return 0;
}

// A global that can be written: a 'let' one cannot change, so a borrow into it stays good across any call
static int loanVarIsMutGlobal(VarDclNode *var) {
    return loanVarIsGlobal(var) && var->perm && (permGetFlags(var->perm) & MayWrite);
}

// Is this place in a 'var' global, or in something reached from one: by the global's own name, or
// through a reference whose loans say it came from one? Which globals a call writes is not
// followed, so a borrow into such a place is asked of every call (reshapeCall's 'globalview')
// 'held' is what the place's root variable holds, asked where the place is through it
static int loanHeldInGlobal(Place *p, PathSet *held) {
    if (loanVarIsMutGlobal(pathVars[p->var].var))
        return 1;
    if (!p->deref)
        return 0;
    if (held == NULL)
        return 0;
    for (uint32_t i = 0; i < held->cnt; ++i) {
        if (held->ids[i] & LoanFar)
            continue;
        Loan *h = &loans[loanOf(held->ids[i])];
        if (h->globalview || loanVarIsMutGlobal(pathVars[h->place.var].var))
            return 1;
    }
    return 0;
}

int loanPlaceInGlobal(Place *p) {
    return loanHeldInGlobal(p, pathVars[p->var].holds);
}

// The 'var' global some loan of 'set' borrows by the global's own name (a borrow held by a reference
// variable, or handed on by a call), one that is not a global of module 'notmod'; NULL if none
VarDclNode *loanSetMutGlobalOutside(PathSet *set, struct ModuleNode *notmod) {
    for (uint32_t i = 0; set && i < set->cnt; ++i) {
        if (set->ids[i] & LoanFar)
            continue;
        VarDclNode *var = pathVars[loans[loanOf(set->ids[i])].place.var].var;
        if (var && loanVarIsMutGlobal(var) && dclInfoGetModule((INode *)var) != notmod)
            return var;
    }
    return NULL;
}

static void loanRootsNote(uint32_t id) {
    Loan *l = &loans[id];
    Place *p = loanShapePlace(l);
    // Through a reference, where the borrow points is what the reference's variable held as
    // the borrow was made (Loan.way): the mark may be made once the variable is out of scope,
    // or holds another reference
    PathSet *held = l->source ? loans[l->source].way : l->way;
    if (loanHeldInGlobal(p, held))
        l->globalview = 1;
    // Read through a 'mut' borrow of the reference (loanShapeRefView): reached by the variable
    // the way starts at and each local it borrows, near and far -- the reference, and what the
    // reference borrows -- so a store or call by any of those names reaches it
    if (l->refway && !p->owned) {
        loanRootsAdd(l, p->var);
        for (uint32_t i = 0; held && i < held->cnt; ++i) {
            Loan *h = &loans[loanOf(held->ids[i])];
            if (h->kind == LoanCaller || h->place.owned || h->place.far || loanVarIsGlobal(pathVars[h->place.var].var))
                l->rootsext = 1;
            else if (!h->place.deref || !h->place.shared)
                loanRootsAdd(l, h->place.var);
        }
        return;
    }
    if (p->owned || p->far) {
        l->rootsext = 1;
        // A borrow into what an owner points at, the owner a local's own ('Rc[mut]', others may own the
        // value too): the local is still a name the call may be lent beside the borrow (loanShapeRootVars)
        if (reshapeIsOwner(l->shapecont) && !p->deref && !p->far && !loanVarIsGlobal(pathVars[p->var].var))
            loanRootsAdd(l, p->var);
        return;
    }
    if (!p->deref) {
        if (loanVarIsGlobal(pathVars[p->var].var))
            l->rootsext = 1;
        else
            loanRootsAdd(l, p->var);
        return;
    }
    // Through a 'uni' reference (a '&uni' parameter, say): reached by its name, and by borrows of
    // what it points at, and by nothing else, the caller having frozen the rest
    if (!p->shared) {
        loanRootsAdd(l, p->var);
        // A 'uni' reference others may reach (Place.uniway): what it borrows has their names too,
        // so it is followed as a shared one is, beside the name it was read by
        if (!p->uniway)
            return;
    }
    if (held == NULL) {
        l->rootsext = 1;
        return;
    }
    int found = 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t i = 0; i < held->cnt; ++i) {
            if (held->ids[i] & LoanFar)
                continue;
            Loan *h = &loans[loanOf(held->ids[i])];
            // (a place read through a 'uni' reference others may reach, Place.uniway, is
            // reached by their names too: it is no local's alone, as an 'owned' one is not)
            if (h->place.owned || h->place.far || h->place.uniway || loanVarIsGlobal(pathVars[h->place.var].var)) {
                if (pass == 0)
                    l->rootsext = 1;
                continue;
            }
            if (h->kind == LoanCaller) {
                // What a '&uni' parameter points at, which the borrows of it taken here are the names of
                if (pass == 1 && !loanRootsHas(l, h->place.var))
                    l->rootsext = 1;
                continue;
            }
            // A reborrow through a reference: what that one held came along, but for a 'uni' one
            if (h->place.deref && h->place.shared)
                continue;
            if (pass == 0) {
                loanRootsAdd(l, h->place.var);
                found = 1;
            }
        }
    }
    if (!found)
        l->rootsext = 1;
}

void loanUnseenSet(uint32_t loan, void *unseen) {
    loans[loan].unseen = unseen;
}

void *loanUnseen(uint32_t loan) {
    return loans[loan].unseen;
}

void loanShapeMark(uint32_t loan, INode *container) {
    if (loans[loan].shapecont == NULL) {
        if (nshapeloans == shapeloancap)
            shapeloans = (uint32_t *)pathGrow(shapeloans, &shapeloancap, sizeof(uint32_t));
        shapeloans[nshapeloans++] = loan;
    }
    loans[loan].shapecont = container;
    loanRootsNote(loan);
}

// A marked loan that points only into storage this function owns (a local, or what a
// local reference holding only borrows of locals points at): a call or a store reaches
// it only through a name for that local or a borrow of it
int loanShapeLocal(uint32_t loan) {
    return loans[loan].nroots > 0 && !loans[loan].rootsext;
}

// A marked loan through references a caller lent and nothing else: it points into storage the
// caller owns, never into a value this function owns whole. Through no owner on the way, which
// may be this function's own (a field of a struct passed by value)
int loanShapeCallerOnly(uint32_t id) {
    Loan *l = &loans[id];
    Place *p = loanShapePlace(l);
    PathSet *way = l->source ? loans[l->source].way : l->way;
    if (l->nroots || !l->rootsext || !p->deref || p->owned || p->ownertype || way == NULL || way->cnt == 0)
        return 0;
    for (uint32_t i = 0; i < way->cnt; ++i) {
        if (loans[loanOf(way->ids[i])].kind != LoanCaller)
            return 0;
    }
    return 1;
}

// Was a marked loan's borrow taken through a borrow of the variable 'var' itself, so that
// what the reference in 'var' points at is where the loan points?
int loanShapeWayBorrows(uint32_t id, uint32_t var) {
    Loan *l = &loans[id];
    PathSet *way = l->source ? loans[l->source].way : l->way;
    for (uint32_t i = 0; way && i < way->cnt; ++i) {
        Loan *h = &loans[loanOf(way->ids[i])];
        if (h->kind != LoanCaller && h->place.var == var && !h->place.deref)
            return 1;
    }
    return 0;
}

// Was a marked loan's view taken through the variable 'var' at all: its own place is read through
// it, or a loan it was reached by (its way, a borrow kept in another variable) is of a place read
// through it, with or without a dereference ('r.view()' for 'r = &mut *out')?
int loanShapeThroughVar(uint32_t id, uint32_t var) {
    Loan *l = &loans[id];
    if (loanShapePlace(l)->var == var || l->place.var == var)
        return 1;
    PathSet *way = l->source ? loans[l->source].way : l->way;
    for (uint32_t i = 0; way && i < way->cnt; ++i) {
        if (loans[loanOf(way->ids[i])].place.var == var)
            return 1;
    }
    return 0;
}

int loanShapeApartFrom(uint32_t id, const LoanReach *r) {
    Loan *l = &loans[id];
    Place *p = loanShapePlace(l);
    PathSet *way = l->source ? loans[l->source].way : l->way;
    if (r->all)
        return 0;
    for (uint8_t k = 0; k < r->nroots; ++k) {
        if (p->var == r->roots[k] || loanRootsHas(l, r->roots[k]))
            return 0;
        for (uint32_t i = 0; way && i < way->cnt; ++i) {
            if (loans[loanOf(way->ids[i])].place.var == r->roots[k])
                return 0;
        }
    }
    return 1;
}

int loanShapeOwnStorage(uint32_t loan) {
    Loan *l = &loans[loan];
    if (!loanShapeLocal(loan) || l->globalview)
        return 0;
    // By type, not by what the local holds now: a callee may store a borrow of the local
    // into it, which the walk does not follow. (A root that is a '&uni' reference is itself
    // a borrow: what is behind it is not this function's storage)
    for (uint8_t i = 0; i < l->nroots; ++i) {
        INode *type = pathVars[l->roots[i]].var->vtype;
        if (type == NULL || itypeIsArena(type) || itypeCarriesEndingBorrow(type))
            return 0;
    }
    return 1;
}

int loanShapeGlobalView(uint32_t loan) {
    if (loans[loan].globalview)
        return 1;
    // Storage the function does not own (reached through a reference a caller lent) of a type some
    // 'var' global reaches: the reference may be that global, which a callee cannot tell. Not
    // where what the borrow points at is something no global holds (loanNoGlobalHolds)
    if (loans[loan].rootsext && !loanHasNoHolder(loan) && reshapeMutGlobalsReach(loans[loan].shapecont))
        return 2;
    return 0;
}

int loanShapeRecordView(uint32_t loan) {
    return loans[loan].rootsext && !loanHasNoHolder(loan) && shapeRecordKeyKnown(loans[loan].shapecont);
}

void loanNoGlobalHolds(uint32_t loan, int noholder) {
    loans[loan].noholder = (uint8_t)noholder;
}

// A loan whose borrows point at what no global could hold: one made so (loanNoGlobalHolds), or a
// reborrow through a reference all of whose loans were ('cause.toText()', 'cause' a '&<Error' that
// 'source' answered). A reference the caller lent, or any loan not so, is not
int loanHasNoHolder(uint32_t loan) {
    if (loans[loan].noholder)
        return 1;
    if (!loans[loan].place.deref)
        return 0;
    PathSet *holds = pathVars[loans[loan].place.var].holds;
    if (holds == NULL || holds->cnt == 0)
        return 0;
    // (the loans of the same container: a borrow's loans of other containers say what else it may hold)
    int found = 0;
    for (uint32_t i = 0; i < holds->cnt; ++i) {
        Loan *h = &loans[loanOf(holds->ids[i])];
        if (h == &loans[loan])
            continue;
        if (h->shapecont != loans[loan].shapecont)
            continue;
        if (!h->noholder)
            return 0;
        found = 1;
    }
    return found;
}

int loanShapeRootVars(uint32_t loan, VarDclNode **out) {
    if (!loanShapeLocal(loan) && !(reshapeIsOwner(loans[loan].shapecont) && loans[loan].nroots > 0))
        return 0;
    for (uint8_t i = 0; i < loans[loan].nroots; ++i)
        out[i] = pathVars[loans[loan].roots[i]].var;
    return loans[loan].nroots;
}

void loanReachInit(LoanReach *r) {
    r->nroots = 0;
    r->ext = 0;
    r->all = 0;
}

void loanReachRoot(LoanReach *r, uint32_t var) {
    if (loanVarIsGlobal(pathVars[var].var)) {
        r->ext = 1;
        return;
    }
    for (uint8_t i = 0; i < r->nroots; ++i) {
        if (r->roots[i] == var)
            return;
    }
    if (r->nroots == 6)
        r->all = 1;
    else
        r->roots[r->nroots++] = var;
}

// What a value carrying these loans can reach: the locals whose storage they borrow, and
// whether anything else (what a caller lent, a global, an owner others own)
void loanReachAdd(LoanReach *r, PathSet *set) {
    if (set == NULL)
        return;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        Loan *l = &loans[loanOf(set->ids[i])];
        if (l->kind == LoanCaller || l->place.owned || l->place.far) {
            r->ext = 1;
            continue;
        }
        if (l->place.deref && l->place.shared) {
            // A reborrow through a reference: what the reference held came along with it
            if (pathVars[l->place.var].holds == NULL)
                r->ext = 1;
            continue;
        }
        // A place of a local, or what a 'uni' reference points at (reached by it and nothing else)
        loanReachRoot(r, l->place.var);
    }
}

// Does a call or store reaching this much reach the storage a marked loan points into?
int loanShapeReaches(uint32_t loan, const LoanReach *r) {
    if (!loanShapeLocal(loan) || r->all)
        return 1;
    for (uint8_t i = 0; i < loans[loan].nroots; ++i) {
        for (uint8_t k = 0; k < r->nroots; ++k) {
            if (loans[loan].roots[i] == r->roots[k])
                return 1;
        }
    }
    return 0;
}


uint32_t loanShapeCount() {
    return nshapeloans;
}

uint32_t loanShapeId(uint32_t i) {
    return shapeloans[i];
}

INode *loanSiteType(uint32_t loan) {
    INode *site = loans[loan].site;
    return site && (isExpNode(site) || site->tag == VarDclTag) ? iexpGetTypeDcl(site) : NULL;
}

int loanFromCaller(uint32_t loan) {
    return loans[loan].kind == LoanCaller;
}

void loanReachAsAlias(uint32_t id) {
    Loan *loan = &loans[id];
    if (loan->kind != LoanCaller)
        return;
    loan->kind = LoanAlias;
    loan->next = pathVars[loan->place.var].loans;
    pathVars[loan->place.var].loans = id;
}

INode *loanShapeContainer(uint32_t loan) {
    return loans[loan].shapecont;
}

void loanShapeOwnerSet(uint32_t loan, INode *owner, int byvalue) {
    loans[loan].shapeowner = owner;
    loans[loan].shapeownerval = owner != NULL && byvalue;
}

int loanShapeOwnerByValue(uint32_t loan) {
    return loans[loan].shapeownerval;
}

INode *loanShapeOwner(uint32_t loan) {
    return loans[loan].shapeowner;
}

void loanShapeDirectSet(uint32_t loan, INode **set) {
    loans[loan].shapedirect = set;
}

INode **loanShapeDirect(uint32_t loan) {
    return loans[loan].shapedirect;
}

// The type of the root the loan's view is into: what its root variable points at where the
// place is through a reference, else the variable's own type. NULL for a place reached through a
// reference read from a borrowed one (far) or one whose referent is not known. 'var' is the root
INode *loanShapeRootType(uint32_t loan, VarDclNode **var) {
    Place *p = loanShapePlace(&loans[loan]);
    if (p->far || (p->deref && p->referent == NULL))
        return NULL;
    VarDclNode *v = pathVars[p->var].var;
    if (var)
        *var = v;
    return p->deref ? p->referent : v->vtype;
}

// Is a variable, or an operand in flight, holding this loan? (flowpath.c, pwOwnHolder)
int loanShapeHeldElsewhere(uint32_t loan) {
    return loanHeldNow(loan);
}

// As loanShapeHeldElsewhere, but not counting the flight of 'operand', the method receiver of the call being
// asked: a temporary reference made for this call is held by nothing else (flowpath.c, pwOwnHolder)
// A receiver that is a call's result ('&[]') has a stand-in variable, which holds what the reference carries
// (pwYieldStandIn): 'own', that holder is the receiver's own, so it is not counted either. A named variable
// holding the loan still is
int loanShapeHeldElsewhereBut(uint32_t loan, INode *operand, VarDclNode *own) {
    Loan *dl = &loans[loan];
    for (uint16_t k = 0; k < dl->nmay; ++k) {
        PathVar *pv = &pathVars[maypool[dl->mayhold + k]];
        if (pathSetHasLoan(pv->holds, loan) && (own == NULL || (void *)pv->var != (void *)own))
            return 1;
    }
    for (uint32_t k = 0; k < nflights; ++k) {
        if (operand && flights[k].operand == operand)
            continue;
        if (pathSetHasLoan(flights[k].loans, loan))
            return 1;
    }
    return 0;
}

int loanShapeInFlight(uint32_t loan) {
    for (uint32_t k = 0; k < nflights; ++k) {
        if (pathSetHasLoan(flights[k].loans, loan))
            return 1;
    }
    return 0;
}

int loanShapeFrozen(uint32_t loan) {
    return loans[loan].kind != LoanAlias;
}

// What the call or the store does, for the message. An enum is asked whether it holds
// another variant afterwards; a collection, whether it moved or freed what it lent
static char *loanShapeReason(ShapeNote *note, char *cont, int sum, char *buf, size_t size) {
    const char *name = note->callee ? &note->callee->namestr : "this call";
    switch (note->why) {
    case ReshapeReceiver:
        if (sum)
            snprintf(buf, size, "'%s' stores over the %s it is called on", name, cont);
        else
            snprintf(buf, size, "'%s' reshapes the %s it is called on: it writes a field of it, runs a finalizer of an element, or moves an element out", name, cont);
        break;
    case ReshapeReceiverUnseen:
        if (sum)
            snprintf(buf, size, "'%s' may store over the %s it is called on, and its body is not visible here, so it is assumed to", name, cont);
        else
            snprintf(buf, size, "'%s' may change the %s it is called on, and its body is not visible here, so it is assumed to change its shape", name, cont);
        break;
    case ReshapeGlobalView:
        snprintf(buf, size, "the borrow points into a 'var' global, and '%s' may %s it by its name: its body is not visible here, or it, or something it calls, does so through a global or runs code the compiler cannot see (a virtual call, a function value)",
            name, sum ? "store over" : "change the shape of");
        break;
    case ReshapeGlobalMaybe:
        snprintf(buf, size, "a 'var' global reaches a %s and this borrow was lent by a caller, so it may point into that global, and '%s' may %s it by its name: its body is not visible here, or it, or something it calls, does so through a global or runs code the compiler cannot see (a virtual call, a function value)",
            cont, name, sum ? "store over" : "change the shape of");
        break;
    case ReshapeUnseen:
        if (sum)
            snprintf(buf, size, "'%s' is handed something that reaches a %s it may store over, and its body is not visible here, so it is assumed to", name, cont);
        else
            snprintf(buf, size, "'%s' is handed something that reaches a %s it may change, and its body is not visible here, so it is assumed to change its shape", name, cont);
        break;
    case ReshapeBody:
        if (sum)
            snprintf(buf, size, "'%s' is handed something that reaches a %s, and it, or something it calls, stores over one", name, cont);
        else
            snprintf(buf, size, "'%s' is handed something that reaches a %s, and it, or something it calls, changes the shape of one", name, cont);
        break;
    case ReshapeDeath:
    case ReshapeDeathGlobal:
    case ReshapeDeathGlobalMaybe:
    {
        // A release: which value, where no line of source says so
        char released[100] = "a value here";
        if (note->call && note->call->tag == VarDclTag && ((VarDclNode *)note->call)->namesym
                && (&((VarDclNode *)note->call)->namesym->namestr)[0] != '-')
            snprintf(released, sizeof(released), "'%s' as its scope ends", &((VarDclNode *)note->call)->namesym->namestr);
        char runs[160] = "code the compiler cannot read (a virtual reference's finalizer, or a generator's)";
        if (note->callee)
            snprintf(runs, sizeof(runs), "'%s'", name);
        if (note->why == ReshapeDeath)
            snprintf(buf, size, "releasing %s runs %s, which changes %s %s, itself or through something it calls, or may",
                released, runs, sum ? "which variant holds a" : "the shape of a", cont);
        else
            snprintf(buf, size, "%s, and releasing %s runs %s, which may %s it by its name: it, or something it calls, does so through a global or runs code the compiler cannot see (a virtual call, a function value)",
                note->why == ReshapeDeathGlobal ? "the borrow points into a 'var' global"
                    : "a 'var' global reaches the type and a caller lent the borrow, which may point into it",
                released, runs, sum ? "store over" : "change the shape of");
        break;
    }
    case ReshapeStore:
        if (note->unseen)
            snprintf(buf, size, "what is behind the virtual reference is not known, and this store frees what could hold what the borrow points at");
        else if (sum)
            snprintf(buf, size, "this store replaces a %s whole, or a value that holds one", cont);
        else
            snprintf(buf, size, "this store replaces a %s, or a value that holds one, or an element of one that owns what the borrow points into, and frees what it owned", cont);
        break;
    default:
        if (sum)
            snprintf(buf, size, "'%s' stores over a %s through a global", name, cont);
        else
            snprintf(buf, size, "'%s' changes the shape of a %s through a global", name, cont);
        break;
    }
    // A call through a virtual reference: the reference can promise what the body hides
    if ((note->why == ReshapeUnseen || note->why == ReshapeReceiverUnseen) && note->call && note->call->tag == FnCallTag
            && (note->call->flags & FlagVDisp)) {
        size_t used = strlen(buf);
        snprintf(buf + used, size - used, " (a virtual reference marked '+ ShapeKeeping' keeps the borrow across the call)");
    }
    return buf;
}

// (a narrowed reference variable's own loan is marked with its type as an owner's is,
// but is no owner: it is reported as the change of what the narrowed name is)
static int loanShapeIsOwner(uint32_t loan) {
    return !loans[loan].repoint && reshapeIsOwner(loans[loan].shapecont);
}

static void loanShapeContName(uint32_t loan, char *buf, size_t size) {
    // Marked for a trait, whose name says nothing of what is held (a closure's is made up)
    if (loans[loan].unseen) {
        snprintf(buf, size, "value behind a virtual reference");
        return;
    }
    if (loanShapeIsOwner(loan) || loans[loan].repoint) {
        // An owner as the type printer spells it: its permission left out where it is the
        // default ('Uni[Item]'), written otherwise ('Rc[mut, Item]')
        char spelled[100] = "";
        itypeSpellCat(spelled, sizeof(spelled), loans[loan].shapecont, 0);
        snprintf(buf, size, "'%s'", spelled);
        return;
    }
    StructNode *st = (StructNode *)loans[loan].shapecont;
    snprintf(buf, size, "'%s'%s", st->namesym ? &st->namesym->namestr : "collection", reshapeIsSum((INode *)st) ? " value" : "");
}

static int loanShapeIsSum(uint32_t loan) {
    return loans[loan].repoint || reshapeIsSum(loans[loan].shapecont);
}

int loanShapeMayMark(uint32_t loan) {
    return loans[loan].shapecont != NULL || loans[loan].lazycont != NULL || loans[loan].refcont != NULL;
}

static void loanShapeEmit(INode *node, uint32_t loan, int why, char *msg) {
    int code = loanShapeIsSum(loan) ? ErrorVariantReshape : why == ReshapeStore ? ErrorShapeStore : ErrorShapeReshape;
    errorMsgNode(node, code, "%s", msg);
    loanStoreNote(loan);
}

// What to do about a borrow held across a change, less the 'before this store' that
// follows it. Behind a virtual reference there is no path of ours to make 'imm' or 'uni'
static const char *loanShapeAdvice(uint32_t loan) {
    return loans[loan].unseen ? "Copy what is needed out of the result"
        : "Reach it through an 'imm' or 'uni' reference, or copy what is needed out";
}

static void loanShapeReport(Pending *pend, INode *usenode) {
    Loan *loan = &loans[pend->loan];
    ShapeNote *note = &shapenotes[pend->other];
    char cont[100];
    char reason[480];
    char where[160];
    char used[160];
    loanShapeContName(pend->loan, cont, sizeof(cont));
    loanWhere(loan, where, sizeof(where));
    char through[224];
    loanShapeThrough(loan, through, sizeof(through));
    VarDclNode *holder = pathVars[pend->holder].var;
    loanUsedText(pend, usenode, used, sizeof(used));
    int sum = loanShapeIsSum(pend->loan);
    const char *what = note->why == ReshapeStore ? "store" : note->why >= ReshapeDeath ? "release" : "call";
    char msg[1400];
    if (pend->holder == yieldHolder) {
        snprintf(msg, sizeof(msg),
            "This %s could change the shape of a %s while the generator's caller may still hold a borrow into it that a 'yield' handed out (made %s, %s): %s. A %s that changes shape may move or free what it lent. Yield a copy, or yield the borrow only once the generator has done changing the %s.",
            what, cont, where, through, loanShapeReason(note, cont, sum, reason, sizeof(reason)), cont, cont);
        loanShapeEmit(pend->access, pend->loan, note->why, msg);
        return;
    }
    if (pathVars[pend->holder].swapped) {
        // The holder is the stand-in for one side of a swap, which has no name
        char change[40];
        snprintf(change, sizeof(change), "%u:%u", pend->access->linenbr, loanColumn(pend->access));
        if (sum)
            snprintf(msg, sizeof(msg),
                "One side of this swap is in one of the variants of a %s (borrowed %s, %s), and is reached before the other side is made, but the %s at %s, made in the other side, could change which variant the %s holds: %s. The swap would then be in another variant's bytes. Do what changes it before the 'is' test or pattern.",
                cont, where, through, what, change, cont, loanShapeReason(note, cont, sum, reason, sizeof(reason)));
        else if (loanShapeIsOwner(pend->loan))
            snprintf(msg, sizeof(msg),
                "One side of this swap is in what a %s owns (borrowed %s, %s), and is reached before the other side is made, but the %s at %s, made in the other side, could replace the %s: %s. Replacing an owner frees what it points at, so the swap would be in freed storage. Make the other side's index first, into a local of its own ('let i = ...; a <-> x[i]').",
                cont, where, through, what, change, cont, loanShapeReason(note, cont, 1, reason, sizeof(reason)));
        else
            snprintf(msg, sizeof(msg),
                "One side of this swap is in what a %s lent (borrowed %s, %s), and is reached before the other side is made, but the %s at %s, made in the other side, could change the shape of the %s: %s. A %s that changes shape may move or free what it lent, so the swap would be in freed storage. Make the other side's index first, into a local of its own ('let i = ...; a <-> x[i]').",
                cont, where, through, what, change, cont, loanShapeReason(note, cont, sum, reason, sizeof(reason)), cont);
        loanShapeEmit(pend->access, pend->loan, note->why, msg);
        return;
    }
    if (pathVars[pend->holder].indexed) {
        // The holder is the stand-in for the place an index picks from, which has no name
        char change[40];
        snprintf(change, sizeof(change), "%u:%u", pend->access->linenbr, loanColumn(pend->access));
        if (sum)
            snprintf(msg, sizeof(msg),
                "The place this index picks from is in one of the variants of a %s (borrowed %s, %s), and is reached before the index is made, but the %s at %s, made in the index, could change which variant the %s holds: %s. The place would then be another variant's bytes. Do what changes it before the 'is' test or pattern.",
                cont, where, through, what, change, cont, loanShapeReason(note, cont, sum, reason, sizeof(reason)));
        else if (loanShapeIsOwner(pend->loan))
            snprintf(msg, sizeof(msg),
                "The place this index picks from is in what a %s owns (borrowed %s, %s), and is reached before the index is made, but the %s at %s, made in the index, could replace the %s: %s. Replacing an owner frees what it points at, so the place would be in freed storage. Make the index first, into a local of its own ('let i = ...; x[i]').",
                cont, where, through, what, change, cont, loanShapeReason(note, cont, 1, reason, sizeof(reason)));
        else
            snprintf(msg, sizeof(msg),
                "The place this index picks from is in what a %s lent (borrowed %s, %s), and is reached before the index is made, but the %s at %s, made in the index, could change the shape of the %s: %s. A %s that changes shape may move or free what it lent, so the place would be in freed storage. Make the index first, into a local of its own ('let i = ...; x[i]').",
                cont, where, through, what, change, cont, loanShapeReason(note, cont, sum, reason, sizeof(reason)), cont);
        loanShapeEmit(pend->access, pend->loan, note->why, msg);
        return;
    }
    if (pathVars[pend->holder].compound && !sum) {
        // The holder is the stand-in for a compound assignment's place, which has no name
        char change[40];
        snprintf(change, sizeof(change), "%u:%u", pend->access->linenbr, loanColumn(pend->access));
        if (loanShapeIsOwner(pend->loan))
            snprintf(msg, sizeof(msg),
                "This compound assignment writes into what a %s owns (borrowed %s, %s), but the %s at %s, made before it writes, could replace the %s: %s. The place is borrowed before the right side is made, and replacing an owner frees what it points at, so the result would be written into freed storage. Make the right side first, into a local of its own ('let v = ...; x += v').",
                cont, where, through, what, change, cont, loanShapeReason(note, cont, 1, reason, sizeof(reason)));
        else
            snprintf(msg, sizeof(msg),
                "This compound assignment writes into what a %s lent (borrowed %s, %s), but the %s at %s, made before it writes, could change the shape of the %s: %s. The place is borrowed before the right side is made, and a %s that changes shape may move or free what it lent, so the result would be written into freed storage. Make the right side first, into a local of its own ('let v = ...; x += v').",
                cont, where, through, what, change, cont, loanShapeReason(note, cont, sum, reason, sizeof(reason)), cont);
        loanShapeEmit(pend->access, pend->loan, note->why, msg);
        return;
    }
    if (sum) {
        // Reported where the stale reference is used again, naming the change. A name
        // flow typing narrowed (the hidden local '-narrow') is named for itself.
        char change[40];
        snprintf(change, sizeof(change), "%u:%u", pend->access->linenbr, loanColumn(pend->access));
        VarDclNode *narrowed = NULL;
        if (strcmp(&holder->namesym->namestr, "-narrow") == 0 && holder->value && holder->value->tag == CastTag
            && isNameUseNode(((CastNode *)holder->value)->exp))
            narrowed = (VarDclNode *)((NameUseNode *)((CastNode *)holder->value)->exp)->dclnode;
        INode *at = usenode->tag == VarDclTag ? pend->access : usenode;
        if (pathVars[pend->holder].compound) {
            snprintf(msg, sizeof(msg),
                "This compound assignment writes into one of the variants of a %s (borrowed %s, %s), but the %s at %s, made before it writes, could change which variant the %s holds: %s. The place is borrowed before the right side is made, so the result would be written into another variant's bytes. Do what changes it before the 'is' test or pattern, or after the assignment.",
                cont, where, through, what, change, cont, loanShapeReason(note, cont, sum, reason, sizeof(reason)));
        }
        else if (pathVars[pend->holder].narrowed) {
            // The name itself, narrowed (pwNarrowName): the use is typed as the variant
            INode *as = itypeGetTypeDcl(((IExpNode *)usenode)->vtype);
            if (as->tag == RefTag)
                as = itypeGetTypeDcl(((RefNode *)as)->vtexp);
            if (loan->repoint)
                snprintf(msg, sizeof(msg),
                    "`%s` may no longer be a %s here: the %s at %s could point `%s` at another value (it was narrowed %s, %s): %s. A name narrowed to a variant reads what it refers to as that variant, so pointing it at another value would have it read what may be another variant's bytes. Test it again with 'is' after the %s, bind the payload by value, or do not use the 'mut' borrow while the name is still to be used as the variant.",
                    &holder->namesym->namestr, &((StructNode *)as)->namesym->namestr, what, change, &holder->namesym->namestr,
                    where, through, loanShapeReason(note, cont, sum, reason, sizeof(reason)), what);
            else {
                snprintf(msg, sizeof(msg),
                    "`%s` may no longer be a %s here: the %s at %s could change which variant the %s holds (it was narrowed %s, %s): %s. A name narrowed to a variant reads the value as that variant, so a change of variant would have it read the wrong bytes. Test it again with 'is' after the %s, bind the payload by value, or do not use the 'mut' borrow while the name is still to be used as the variant.",
                    &holder->namesym->namestr, &((StructNode *)as)->namesym->namestr, what, change, cont, where, through,
                    loanShapeReason(note, cont, sum, reason, sizeof(reason)), what);
            }
        }
        else if (narrowed) {
            RefNode *reftype = (RefNode *)itypeGetTypeDcl(holder->vtype);
            StructNode *variant = (StructNode *)itypeGetTypeDcl(reftype->vtexp);
            snprintf(msg, sizeof(msg),
                "`%s` may no longer be a %s here: the %s at %s could change which variant the %s it refers to holds (it was tested %s, through a path other references share): %s. A name narrowed to a variant reads the value as that variant, so a change of variant would have it read the wrong bytes. Test it again with 'is' after the %s, or reach it through an 'imm' or 'uni' reference.",
                &narrowed->namesym->namestr, &variant->namesym->namestr, what, change, cont, where,
                loanShapeReason(note, cont, sum, reason, sizeof(reason)), what);
        }
        else
            snprintf(msg, sizeof(msg),
                "'%s', a reference into one of the variants of a %s (made %s, %s), is used here after the %s at %s, which could change which variant the %s holds: %s. A reference into a variant reads the value as that variant, so a change of variant would have it read the wrong bytes. %s, or do not use '%s' after this %s.",
                &holder->namesym->namestr, cont, where, through, what, change, cont,
                loanShapeReason(note, cont, sum, reason, sizeof(reason)), loanShapeNarrowAdvice(loan),
                &holder->namesym->namestr, what);
        loanShapeEmit(at, pend->loan, note->why, msg);
        return;
    }
    if (loanShapeIsOwner(pend->loan)) {
        snprintf(msg, sizeof(msg),
            "This %s could replace the %s that owns what '%s' still holds a borrow into (made %s, through a path other references share), used again %s: %s. Replacing an owner frees what it points at, so the borrow would dangle. Reach it through an 'imm' or 'uni' reference, or copy what is needed out before this %s.",
            what, cont, &holder->namesym->namestr, where, used, loanShapeReason(note, cont, 1, reason, sizeof(reason)), what);
        loanShapeEmit(pend->access, pend->loan, note->why, msg);
        return;
    }
    snprintf(msg, sizeof(msg),
        "This %s could change the shape of a %s while '%s' still holds a borrow into it (made %s, through a path other references share), used again %s: %s. A %s that changes shape may move or free what it lent. %s before this %s.",
        what, cont, &holder->namesym->namestr, where, used, loanShapeReason(note, cont, sum, reason, sizeof(reason)), cont,
        loanShapeAdvice(pend->loan), what);
    loanShapeEmit(pend->access, pend->loan, note->why, msg);
}

void loanShapeNow(INode *call, uint32_t loan, int why, Name *callee) {
    if (!loanReportOnce(call))
        return;
    ShapeNote note = { call, callee, (uint8_t)why, loans[loan].unseen != NULL };
    char cont[100];
    char reason[480];
    char where[160];
    loanShapeContName(loan, cont, sizeof(cont));
    loanWhere(&loans[loan], where, sizeof(where));
    int sum = loanShapeIsSum(loan);
    const char *what = why == ReshapeStore ? "store" : why >= ReshapeDeath ? "release" : "call";
    char msg[1400];
    char through[224];
    loanShapeThrough(&loans[loan], through, sizeof(through));
    if (sum)
        snprintf(msg, sizeof(msg),
            "This %s could change which variant a %s holds while a reference into one of its variants (made %s, %s) is still to be used by this %s or by a value around it: %s. A reference into a variant reads the value as that variant, so a change of variant would have it read the wrong bytes. %s.",
            what, cont, where, through, what, loanShapeReason(&note, cont, sum, reason, sizeof(reason)),
            loanShapeNarrowAdvice(&loans[loan]));
    else if (loanShapeIsOwner(loan))
        snprintf(msg, sizeof(msg),
            "This %s could replace the %s that owns what a borrow (made %s, through a path other references share) points into, which is still to be used by this %s or by a value around it: %s. Replacing an owner frees what it points at, so the borrow would dangle. Reach it through an 'imm' or 'uni' reference, or copy what is needed out before this %s.",
            what, cont, where, what, loanShapeReason(&note, cont, 1, reason, sizeof(reason)), what);
    else
        snprintf(msg, sizeof(msg),
            "This %s could change the shape of a %s while a borrow into it (made %s, through a path other references share) is still to be used by this %s or by a value around it: %s. A %s that changes shape may move or free what it lent. %s before this %s.",
            what, cont, where, what, loanShapeReason(&note, cont, sum, reason, sizeof(reason)), cont,
            loanShapeAdvice(loan), what);
    loanShapeEmit(call, loan, why, msg);
}

// Is the entry a borrow that a method handed out of the variable's own storage (an element of a list
// it owns)? A borrow of the whole variable ('&mut b' lent to a call) points at no storage a field's
// release frees
int loanOwnPlace(uint32_t entry, uint32_t var) {
    Loan *l = &loans[loanOf(entry)];
    return !(entry & LoanFar) && l->kind != LoanCaller && l->place.var == var && !l->place.deref && !l->place.far
        && (l->by != NULL || (l->place.ownertype != NULL && !l->place.owned));
}

// 'who' dies with a borrow into its own storage (made at the loan's place), and its parts die in
// order: 'reshaper' runs first and changes that storage, then 'reader' reads a borrow it holds
void loanSelfDeath(INode *site, uint32_t entry, Name *reshaper, Name *reader) {
    if (!loanReportOnce(site))
        return;
    char where[160];
    loanWhere(&loans[loanOf(entry)], where, sizeof(where));
    errorMsgNode(site, ErrorShapeReshape,
        "This release runs '%s', which could change the shape of something this value holds a borrow into (made %s, into its own storage), and then '%s', which may read that borrow. The parts of a value are released in order, its own 'final' first, then its fields as declared. Declare the field that holds the borrow before the one that owns what it points into.",
        reshaper ? &reshaper->namestr : "a 'final'", where, reader ? &reader->namestr : "a 'final'");
}

// The call at 'call' could reshape the collection the loan borrows into: every
// holder that holds the loan gets a pending conflict, which its next use fires
void loanShapePend(INode *call, uint32_t loan, int why, Name *callee) {
    Loan *l = &loans[loan];
    uint32_t note = 0;
    int have = 0;
    for (uint32_t k = 0; k < l->nmay; ++k) {
        uint32_t holder = maypool[l->mayhold + k];
        PathVar *hv = &pathVars[holder];
        if (!pathSetHasLoan(hv->holds, loan))
            continue;
        uint32_t key = 0x08000000u | loan;
        uint32_t id = mapGet(call, key, holder);
        if (!id) {
            if (!have) {
                if (nshapenotes == shapenotecap)
                    shapenotes = (ShapeNote *)pathGrow(shapenotes, &shapenotecap, sizeof(ShapeNote));
                note = nshapenotes++;
                shapenotes[note].call = call;
                shapenotes[note].callee = callee;
                shapenotes[note].why = (uint8_t)why;
                shapenotes[note].unseen = l->unseen != NULL;
                have = 1;
            }
            if (npendings >= pendingcap)
                pendings = (Pending *)pathGrow(pendings, &pendingcap, sizeof(Pending));
            id = npendings++;
            Pending *pend = &pendings[id];
            pend->access = call;
            pend->loan = loan;
            pend->other = note;
            pend->holder = holder;
            pend->kind = PendingShape;
            pend->fired = 0;
            mapPut(call, key, holder, id);
        }
        if (!pathSetHas(hv->pending, id))
            pathSetFacts(holder, hv->holds, pathSetAdd(hv->pending, id));
        if (holder == yieldHolder)
            loanUse(holder, call);
    }
}

// Does this set entry's loan keep every other holder from writing what it
// borrows while it is used: a read-only or exclusive loan of a place that
// nothing else reaches, as against one through a shared path or a caller's?
int loanExcludesWriters(uint32_t entry) {
    Loan *loan = &loans[entry & LoanIdMask];
    // A read-only loan of a place that a 'mut' borrow of it, held now, also reaches excludes nobody
    if (loan->kind == LoanShared)
        return !loanAliasHeld(loan->place.var);
    return loanIsExclusive(entry);
}

Place *loanPlaceOf(uint32_t entry) {
    return &loans[entry & LoanIdMask].place;
}

void loanElemViewSet(uint32_t loan) {
    loans[loan].elemview = 1;
}

int loanElemView(uint32_t entry) {
    return loans[entry & LoanIdMask].elemview;
}

int loanIsCallerOwn(uint32_t entry) {
    return loans[entry & LoanIdMask].kind == LoanCaller && loans[entry & LoanIdMask].part == LifePartOwn;
}

// Where a loan marked as a borrow into a shape-changing value points: its own place,
// or, for a reference narrowed into an enum's variant that was read from a hidden
// variable holding one borrow ('match &mut m.a' captures '&mut m.a' in one), the place
// that borrow was of
static Place *loanShapePlace(Loan *l) {
    return l->source ? &loans[l->source].place : &l->place;
}

// A narrowed reference's loan, made of the place its hidden variable is read through:
// when that variable holds exactly one borrow made here (what a caller lent it through
// a parameter is no borrow of a place of this function), the enum is that borrow's
// place, which tells the enum apart from another of the same type
void loanShapeSource(uint32_t loan, PathSet *holds) {
    if (holds == NULL)
        return;
    uint32_t src = 0;
    for (uint32_t i = 0; i < holds->cnt; ++i) {
        uint32_t entry = holds->ids[i];
        uint32_t id = loanOf(entry);
        if (id == loan || loans[id].kind == LoanCaller)
            continue;
        if ((entry & LoanFar) || src != 0)
            return;
        src = id;
    }
    if (src != 0 && loans[src].source == 0)
        loans[loan].source = src;
}

// Is the place 'pl' the very place (or part of it, or holding it) the loan borrows?
int loanShapeSamePlace(uint32_t loan, Place *pl) {
    Place *lp = loanShapePlace(&loans[loan]);
    return lp->var == pl->var && lp->deref == pl->deref && placeOverlaps(lp, pl);
}

// Is this set entry's loan a mutable borrow of a source nothing else reaches (a
// local, or what 'uni' references reach)? Whoever holds it holds the only path
int loanIsExclusive(uint32_t entry) {
    Loan *loan = &loans[entry & LoanIdMask];
    // A 'mut' borrow of a 'uni' source is exclusive until another name for the source is met,
    // frozen or not (loanFreezeWritable). A borrow with a second name (loanCopied) is not
    if (loan->copied)
        return 0;
    if (loan->uniq)
        return !loan->aliased && (loan->kind == LoanExcl || loan->kind == LoanAlias);
    return loan->kind == LoanExcl;
}

// Is the place 'pl' a different part of the very root the loan borrows from (another
// field of the same struct, through the same reference)? Nothing reached by a path
// that diverges from the loan's can be what the loan points into
int loanShapeDisjoint(uint32_t loan, Place *pl) {
    Place *lp = loanShapePlace(&loans[loan]);
    if (lp->var != pl->var || lp->deref != pl->deref || placeOverlaps(lp, pl))
        return 0;
    // Two fields past an owner others may own too (an 'Rc[mut, ..]' field) may own one collection:
    // only a path diverging before every such dereference (Place.owned) is another collection
    uint8_t n = lp->nsteps < pl->nsteps ? lp->nsteps : pl->nsteps;
    uint8_t d = 0;
    while (d < n && !(lp->steps[d] != pl->steps[d] && (lp->steps[d] & 1) == 0 && (pl->steps[d] & 1) == 0))
        ++d;
    return lp->owned <= d && pl->owned <= d;
}

// Is the argument borrow 'site' (the borrow expression itself), whose loan is among those its value
// carries ('set': the loan it made, and what the root of its place holds), of a place that
// diverges from the shape loan's, as loanShapeDisjoint says of one place? Then the argument is a
// value of the function's own, apart from the collection the loan points into. A place reached
// through a reference read from a borrowed one ('far') says nothing of where it is
int loanShapeDisjointAt(uint32_t loan, PathSet *set, INode *site) {
    if (set == NULL)
        return 0;
    for (uint32_t i = 0; i < set->cnt; ++i) {
        Loan *l = &loans[loanOf(set->ids[i])];
        if (l->site == site && l->kind != LoanCaller)
            return !l->source && !l->place.far && loanShapeDisjoint(loan, &l->place);
    }
    return 0;
}

// Is the loan what the caller lent through a parameter? Frozen by the caller, so the caller's
// other names are shut out, but a name in this function is stopped by no freezing of its own
int loanShapeIsCaller(uint32_t loan) {
    return loans[loan].kind == LoanCaller;
}
