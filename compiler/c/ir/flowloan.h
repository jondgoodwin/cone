/** Borrow freezing: the loan walk's client
 * @file
 *
 * A borrow held in a local freezes its source until the borrow's last use: a
 * source reached as 'uni' (a local, or through 'uni' references) against
 * whatever the borrow's permission forbids; a source reached through a shared
 * path (a 'mut' or 'ro' reference, a 'Rc[mut, T]' owner) only against ending,
 * and against a borrow that would promise more than the path can. A
 * loan is one borrow of a place; a holder is a variable whose type carries a
 * borrow; an access is anything done to a place. At an access that conflicts
 * with a loan a holder still holds, a pending conflict is recorded against the
 * holder; a later use of the holder fires it (ErrorFrozen), and reassigning the
 * holder, or its leaving scope, drops it. flowpath.c walks the paths and calls
 * these; compiler/c/doc/phases/flow.md, "The loan walk", is the note.
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef flowloan_h
#define flowloan_h

// Start one function's walk: its loans and pending conflicts are its own
void loanWalkBegin();

// A value's loans are of two kinds, kept apart in one set. A *near* loan is
// one of a place the value's own borrows point at: what a reference points
// at, what a struct's borrow fields do. A *far* loan is one those places hold
// in turn, a borrow or more further on: borrowing 'q', which holds the
// caller's borrow, points at 'q' (near) and reaches the caller's place only
// through it (far). A store through the reference lands in the near places
// only. An entry is a loan's id, with LoanFar set for a far one. Where the
// walk cannot tell (a call's result, what a call may store), a loan is both,
// an entry of each kind, which only refuses more; so a loan only near is
// exactly where the value points, held by it nowhere further on, and what is
// read through the value never carries it (pathSetThrough).
//
// An entry may also carry a slot's tag: held by a struct declaring lifetimes
// (lifetime.h), it says in which of them the loan is held -- the struct the
// holder's own type is, or, for a borrowed reference, the one it points at.
// A read of a field carries only the loans of the slots it holds, and those
// with no tag, which may be anywhere. A tag is set only where it is known
// exactly (a struct literal's field, a store into a field, a parameter's
// caller loans), and dropped wherever a value leaves the struct.
#define LoanFar 0x80000000u
// A blind loan is one a closure holds for a capture that its '()' signature
// gives out to nothing (FieldDclNode.capblind): the closure keeps it frozen, and
// a value that cannot hold a closure, so could not call it, does not get it
#define LoanBlind 0x20000000u
#define LoanTagShift 24
#define LoanTagMask (0x1Fu << LoanTagShift)
#define LoanIdMask 0x00FFFFFFu
#define loanOf(entry) ((entry) & LoanIdMask)
#define loanTag(entry) (((entry) & LoanTagMask) >> LoanTagShift)

// The access a borrow with the permission 'perm' makes of what it borrows
int loanBorrowAccess(INode *perm);

// The loan made by the borrow at 'site' of the place 'pl', with the permission
// 'perm'. A site walked again (a loop body) makes the same loan.
uint32_t loanMake(INode *site, Place *pl, INode *perm);
uint32_t loanMakeView(INode *site, Place *pl, INode *perm, uint32_t n);

// A caller loan of the parameter 'var': a stand-in for whatever the caller
// lent through it, which no access here conflicts with and which outlives the
// call, one per part of what it lends (LifePart, lifetime.h): what its own
// reference points at, and what that holds, whole or by slot. A parameter
// whose type carries a borrow holds them from the start.
uint32_t loanCaller(uint32_t var, uint32_t part);

// The variable at the root of the place a loan borrows
uint32_t loanRoot(uint32_t loan);

// Does a loan borrow what its root variable points at -- a reborrow through
// a reference, or what a caller lent -- rather than the variable's own storage?
int loanThrough(uint32_t loan);

// May the borrow that made this loan write?
int loanWrites(uint32_t loan);

// The variable a loan is of what a caller lent through: a caller loan, or a reborrow through a
// reference (a place reached by '*'). Else 0. Whether that variable is a parameter is the asker's
uint32_t loanViaVar(uint32_t loan);

// Is a loan one of a place reached through the variable 'var' -- of what it
// points at -- by name? Not a caller loan, which stands for what the caller lent
// and is not a name that a store over the variable stales.
int loanNamesThrough(uint32_t loan, uint32_t var);

// Does a loan borrow the whole of its root, or of what its root points at,
// not a part of it?
int loanWhole(uint32_t loan);

// Is a loan rooted in this function's own storage -- a local, or a by-value
// parameter, or what an owner held in one owns -- so that it ends with the
// call? A caller loan, a loan of a global and a reborrow through a reference
// are not: a reborrow's lifetime is that of the loans the reference held,
// which come along with it.
int loanIsLocal(uint32_t loan);

// Is a loan a borrow of a thread-local (the current worker's copy)? loanIsLocal
// counts it too, so it ends at a seam and may not outlive the call
int loanIsThreadLocal(uint32_t loan);
int loanVarIsThreadLocal(VarDclNode *var);

// A loan in 'set' rooted in this function's own storage, or 0
uint32_t loanLocalIn(PathSet *set);

// May a reference holding 'refholds' point somewhere that outlives this
// function: at what a caller lent, at a global, at what an owner others may
// own too owns ('Rc'), or at nothing the walk knows of? Only its near loans
// are where it points, unless 'beyond' asks about every place it reaches, a
// borrow or more further on too. 'referent', the type it points at where
// known (else NULL), sets aside loans of other structs, which are held in
// what it points at rather than pointed at.
int loanMayPointOut(PathSet *refholds, INode *referent, int beyond);

// A value carrying the local loan 'loan' escapes the function at 'node':
// returned, stored where it may outlive the function, or handed to a call
// that may store it so; or one carrying the caller loan 'loan' is stored
// into a global
enum LoanEscape {
    LoanEscapeReturn,
    LoanEscapeStore,
    LoanEscapeCall,
    LoanEscapeJoin,     // borrows made one value: a literal, or a field assigned on a local aggregate
};
void loanEscape(INode *node, uint32_t loan, int how);

// A loan in 'set' of a place reached through the reference variable 'var', by
// name (not a caller loan), or 0: a borrow of what 'var' points at, itself
// (never of where a borrowed reference that is a field of it points)
uint32_t loanNamedThroughIn(PathSet *set, uint32_t var);

// A value carrying 'loan', a borrow of part of what the reference variable
// 'target->var' points at, is stored in that same value (LoanEscapeStore at
// 'node'), or handed to a call that could store it there (LoanEscapeCall): a
// value holding a borrow of its own storage, which the caller may change or
// move
void loanSelfStore(INode *node, uint32_t loan, Place *target, int how);

// Named lifetimes (lifetime.h). A caller loan stands for the lifetimes of the
// part of its parameter it lends: a value may carry it where its type holds
// one they flow to by the signature's order (lifePartFlows). 'sig' is the
// function's own signature.
//
// A caller loan in 'set' whose part flows to no lifetime a value of the type
// 'wanted' holds -- one returned, say -- or 0
uint32_t loanCallerApart(FnSigNode *sig, PathSet *set, INode *wanted);

// A caller loan among 'stored' that may not be stored where a reference
// holding 'refholds' points (its near loans, or every one with 'beyond'):
// what a borrowed parameter points at holds only the lifetimes its type gives
// it there -- in the field the store lands in, where 'landing' names its
// slots, of a struct declaring lifetimes. Returns 0, or the loan, with the
// parameter whose place it may not go in as 'through'.
uint32_t loanStoredApart(FnSigNode *sig, PathSet *stored, PathSet *refholds, int beyond, uint32_t landing,
    VarDclNode **through);

// Do two parameter types borrow under the same written lifetime name? One
// name ties them: a store between them is legal in the body, and the caller
// is held to the tie (loanStoredApart, pwCallStores)
int loanSameOwnName(INode *a, INode *b);

// What an arena reached through a reference takes of caller loans: only those
// of the parameter the reference holds a loan of, the arena's own (Bug 48's
// exception, Bug 51). Returns the first stored caller loan that is not, or 0,
// with the parameter it was stored through as 'through'. 'root' as in loanArenaChecked.
uint32_t loanArenaApart(PathSet *stored, PathSet *arenaholds, VarDclNode *root, VarDclNode **through);

// Whether a store through a reference holding 'refholds' is into a node of an
// arena a caller may keep, reached by a route that shows the body nothing of
// what else the caller lent (loanArenaApart then decides what it may store).
// 'byparm' when the reference was reached from a parameter by field steps and
// dereferences alone, a path whose places a caller's own check sees.
// Bug 65: a reference reached by parameter is asked too, unless 'readsnothing':
// the node stored into is of a type whose death reads no borrow (#992's exception).
int loanArenaNodeBarred(PathSet *refholds, int byparm, int readsnothing);

// Whether the arena reference holding 'arenaholds' is checked at all: not
// where it holds no loan but what was stored through it (made from a raw
// pointer, the one trusted route), and holds no loan a caller lent through
// 'root', the variable the arena was reached from (NULL where that is not
// known: no caller loan at all).
int loanArenaChecked(PathSet *stored, PathSet *arenaholds, VarDclNode *root);

// A loan in 'set' that is not global -- a caller loan, or one of this
// function's own storage -- or 0
uint32_t loanNotGlobalIn(PathSet *set);

// The same, among only its near loans ('near'), its far ones ('far'), or both
uint32_t loanNotGlobalInAs(PathSet *set, int near, int far);

// A far loan in 'set' -- held inside what a value points at -- not known to
// last 'bound' in the signature 'sig': one of this function's own storage,
// or a caller loan of a part whose lifetime its order does not say outlasts
// 'bound'; or 0
uint32_t loanNotBoundIn(FnSigNode *sig, PathSet *set, Name *bound);

// A loan in 'set', near or far, not known to be global in the signature
// 'sig': one of this function's own storage, or a caller loan of a part
// whose lifetime its order does not say outlasts ''static'; or 0
uint32_t loanNotStaticIn(FnSigNode *sig, PathSet *set);

// Report a caller loan whose lifetime may not go where it is carried at
// 'node': returned (LoanEscapeReturn), stored where 'through' points
// (LoanEscapeStore), or handed to a call that may store it there
// (LoanEscapeCall)
void loanApart(INode *node, uint32_t loan, VarDclNode *through, int how);

// Report a loan that is not global handed to a ''static' parameter at 'node',
// or, where 'tparm' names one, for a part the type parameter's ''static'
// bound makes global
void loanNotGlobal(INode *node, uint32_t loan, Name *tparm);

// Report a loan that is not global put, at 'node', into a place whose type
// holds only ''static' borrows: the field 'field' of the struct 'strname'
// (with the spelling for a struct holding a borrow that ends), or, where
// 'field' is NULL, a variable or what a reference points at
void loanNotGlobalStatic(INode *node, uint32_t loan, Name *strname, Name *field);

// Report, at 'node', a loan held inside a value stored or returned where a
// virtual reference's bound says what it points at holds lasts 'bound'
void loanNotBound(INode *node, uint32_t loan, Name *bound);

// Report, at 'node', a loan held inside a value converted to an owning
// virtual reference, which holds only global borrows
void loanNotBoxable(INode *node, uint32_t loan);

// The loan the borrow at 'site' made, or 0
uint32_t loanAt(INode *site);

// A seam ('await' in an actor's method; flowpath.c, pwSeam). Every borrow
// that is not global ends there, as a scope ending ends the borrows of what it
// declared: a holder still holding one gets a pending conflict, which fires,
// as the ordinary borrow-no-longer-valid ErrorFrozen pointing at the seam, if
// the holder is used again. A global borrow is ''static', and passes.
//
// Is a loan global: of a global's storage, or a reborrow through a reference
// whose own loans come along with it -- neither a caller loan nor one of this
// function's own storage (loanNotGlobalIn's test)?
int loanIsGlobal(uint32_t loan);

// Is a loan rooted at a global (or a static): of its storage, or of what a
// reference held in one points at? A reborrow through any other reference is
// not: it is what a ''static' borrow cannot be (pwCall's 'globalonly').
int loanOfGlobal(uint32_t loan);

// Does a holder holding 'holds' hold a borrow that is not global? The loan to
// name in a message, the borrow it was given where that can be told, or 0
uint32_t loanSeamEnds(PathSet *holds);

// The pending conflict of the seam 'seam' ending 'loan', which 'holder' holds
uint32_t loanSeamPending(INode *seam, uint32_t loan, uint32_t holder);

// A generator's seam ('yield'; flowpath.c, pwYield) keeps every borrow but one
// of the generator's own ground: of a local, or into the generator itself, where
// the parameters it holds by value are (reached through its own 'self', not past
// a reference it holds). Is this loan such a borrow? The first such loan of a
// set, or 0; and the pending conflict of the seam ending 'loan' for 'holder',
// which fires, as the ordinary borrow-no-longer-valid ErrorFrozen pointing at
// the seam, if the holder is used again
int loanIsGenOwn(uint32_t loan);
uint32_t loanGenOwnIn(PathSet *set);
uint32_t loanYieldPending(INode *seam, uint32_t loan, uint32_t holder);

// The stand-in for the caller of a generator (flowpath.c, pwYield): what a
// 'yield' hands out it holds from there to the end of the body, since the caller
// may keep the value as long as the generator lives. An access or a call that
// conflicts with what it holds is reported where it is made, not at a later use
void loanYieldHolder(uint32_t var);

// The live mark of 'holder' at the seam 'seam': a pending entry that, fired by
// the variable's next use, records it as used after the seam (pathSeamLive),
// and reports nothing. Any variable may carry one, not only a holder.
uint32_t loanSeamLive(INode *seam, uint32_t var);

// Where a lock's guard gives its lock back (flowpath.c, pwLockPoint). The live
// mark of the guard 'guard' at a point after the statement 'site' (kind 0) or
// at the start of the block 'site' (kind 1): a pending entry a use of any
// holder of the guard's borrow fires, on any path from there. A point whose
// mark is never fired has no use of the borrow after it on any path, and is
// where the lock goes back (loanLockStillLive says it was fired).
uint32_t loanLockLive(INode *site, int kind, uint32_t guard);
int loanLockStillLive(uint32_t id);

// Does a loan set hold a loan rooted at the variable 'root'? A set of every
// loan does. Does an operand in flight carry one?
int loanSetRootedAt(PathSet *set, uint32_t root);
int loanFlightRootedAt(uint32_t root);

// The loans in flight across a seam -- an operand already walked whose call
// or value is made after it -- are used after it: one that is not global is
// reported at once, at the operand when it was made by a call or a temporary
// (ErrorAwaitLeftCall: only a plain path is reached again after the seam,
// awaitReReached), and otherwise at the seam
void loanSeamFlight(INode *seam);

// An access to a place: each holder that may hold a loan it conflicts with gets
// a pending conflict, which fires if the holder is used again
void loanAccess(Place *pl, int access, INode *node);

// The same, made through a borrow of the reference the loans are rooted at: a view
// the shape check follows is left to it (flowpath.c, pwAccessBeyond)
void loanAccessBeyond(Place *pl, int access, INode *node);

// A lend of the place 'pl' that may write it ('access' a 'mut' or 'uni' borrow):
// refused where the value there holds a borrow of a part of itself
void loanSelfLent(INode *site, Place *pl, int access);

// A move of the place 'pl' to a new holder: refused where the value there holds
// a borrow of a part of itself
void loanSelfMoved(INode *site, Place *pl);

// A use of a holder: its pending conflicts fire, each reported once
void loanUse(uint32_t var, INode *usenode);

// Control returns to the caller at 'exit', which then reads what was stored
// through the parameter 'var': its pending conflicts with a loan in 'handed'
// fire, reported as a use the caller makes
void loanHandedBack(uint32_t var, PathSet *handed, INode *exit);

// A holder now may hold these loans: remember it with each, so an access to a
// loan's place finds the holders to ask
void loanHeldBy(uint32_t var, PathSet *holds);

// The loans of a borrow of the variable 'var's own storage, one at a time: the
// one after 'loan' (0 for the first), or 0 after the last
uint32_t loanOwnNext(uint32_t var, uint32_t loan);

// The 'k'th variable that may hold this loan, or 0 after the last
uint32_t loanMayHolder(uint32_t loan, uint32_t k);

// A method's returned borrow carries this loan: name the method in a message
void loanReturnedBy(uint32_t loan, Name *method);

// Downcasts (flowpath.c, "A downcast of a trait object"). The loan to hold for 'loan' in a
// value that may point into the concrete value behind a trait object of 'trait'; the trait of
// the first such loan in 'set', and its trait; a borrow that passed a shared owner from there,
// which may not leave the function, and its report
uint32_t loanNarrow(uint32_t loan, INode *trait);
uint32_t loanNarrowedLoan(PathSet *set);
INode *loanNarrowedIn(PathSet *set);
void loanHiddenSet(uint32_t loan, INode *trait);
INode *loanHidden(uint32_t loan);
void loanHiddenLeaves(INode *node, uint32_t loan, int how);

// Is the loan's place in what a shared owning reference holds, where others may write?
int loanThroughSharedOwner(uint32_t loan);

// A second loan beside an argument's 'base' for a container a result may point into, reached
// through a shared owner from that argument, 'n' telling the containers of one argument apart
uint32_t loanMakeReach(INode *site, uint32_t n, uint32_t base);

// Is the loan a 'mut' borrow of a place reached as 'uni', which leaves it writable by its
// own name? A read-only one beside such a borrow? Is it of a place reached through a shared
// path that writes by it? And the second loan beside such a 'base' for a container its place
// owns
int loanLeavesWriters(uint32_t loan);
int loanBesideWriter(uint32_t loan);
int loanSharedWriters(uint32_t loan);
uint32_t loanMakeOwned(INode *site, uint32_t n, uint32_t base);

// A call to this function, whose signature names no lifetime, was passed the
// borrow that made this loan, and its result carries it by that unannotated
// rule: name the signature where a holder's use is refused
void loanTiedBy(uint32_t loan, FnDclNode *fn);

// A call 'fn' could store this loan's borrow only through the capture 'cap' of
// the closure 'clo': a refusal of it gets a note at the literal
void loanStoreBy(uint32_t loan, ClosureInfo *clo, ClosureCap *cap, Name *fn);

// The same for each loan in 'set' that the borrow expression 'site' made
void loanTiedAt(PathSet *set, INode *site, FnDclNode *fn);

// The borrow a call returned carries this loan of a place reached through a
// shared path, and the place's container may move what it lent when it
// changes: the loan freezes the place, as a local's would
void loanFreezeShared(uint32_t loan);
// The same for a borrow that writes where the shape check does not follow the loan: the
// place is frozen against everything
void loanFreezeWritable(uint32_t loan);

// A place whose source has a 'mut' borrow live now besides the name it is reached by (a
// borrow of a place reached as 'uni' is an alias loan: several may be held at once, and the
// source stays usable as one more alias). A borrow of it that returns a borrow into a
// collection that changes shape is then marked for the shape check, as one through a shared
// path is, and a read-only loan of it no longer excludes writers
int loanAliasedAt(Place *pl);
int loanUniqAlias(uint32_t loan);
int loanIsAliased(uint32_t loan);
int loanHoldsUniqMut(PathSet *holds);
// Is this a variable the compiler made, not one the program names?
int loanVarIsMade(VarDclNode *var);
// A value holding these loans was copied: each 'mut' borrow among them of a place reached as
// 'uni' now has another name for that place
void loanCopied(PathSet *holds);
// A borrow into a shape-changing container through a source no other name reaches yet:
// marked (loanShapeMark) when one does
void loanShapeLazy(uint32_t loan, INode *container);

// What a call or a store can reach of this function's own storage: the locals whose
// storage the loans it is handed borrow, 'ext' where anything else (what a caller lent, a
// global, an owner others own), 'all' where it may be any loan. A marked loan that points
// only into locals (loanShapeLocal) is reached only by a call or store that reaches one of
// them (loanShapeReaches)
typedef struct {
    uint32_t roots[6];
    uint8_t nroots;
    uint8_t ext;
    uint8_t all;
} LoanReach;
void loanReachInit(LoanReach *r);
void loanReachRoot(LoanReach *r, uint32_t var);
void loanReachAdd(LoanReach *r, PathSet *set);

int loanShapeLocal(uint32_t loan);
// Is what a marked loan points into held in this function's own storage alone, with nothing
// there able to lead back? Reached from locals by what they own uniquely (no shared owner,
// caller's reference or global on the way), each of a type that can hold no borrow, so none
// of itself. An owner there is replaced only through a borrow of such a local, which a call
// is then lent beside it
int loanShapeOwnStorage(uint32_t loan);
int loanPlaceInGlobal(Place *pl);
// The 'var' global a loan of the set borrows by its own name that is not a global of 'notmod'
// (flowGateGlobalHanded's reference-variable case), or NULL
VarDclNode *loanSetMutGlobalOutside(PathSet *set, struct ModuleNode *notmod);
// A marked loan into a 'var' global, or into something reached from one (1), or reached through a
// reference a caller lent where a 'var' global reaches its type (2): every call is asked whether it may
// write it (reshapeCall's 'globalview')
int loanShapeGlobalView(uint32_t loan);
// The same for a library's private global, known only by what an include file records ('@reshapes'):
// a loan reached through a reference a caller lent, of a type some include file records. Asked of a call
// that may be any function (flowpath's call walk), not of a named one, whose own record says
int loanShapeRecordView(uint32_t loan);
// A call result's loan whose borrows point at values of a trait that no global could hold
// ('&<Error', beside globals that hold no Error): no global is another way to what it lent
void loanNoGlobalHolds(uint32_t loan, int noholder);
int loanHasNoHolder(uint32_t loan);
int loanShapeReaches(uint32_t loan, const LoanReach *r);
// A marked loan through references a caller lent and nothing else: never into a value this
// function owns whole
int loanShapeCallerOnly(uint32_t loan);
// A marked loan that points into none of the locals 'r' reaches: not one of its roots, nor on
// the way to the place it borrows
int loanShapeApartFrom(uint32_t loan, const LoanReach *r);
// The locals a loan that points only into locals points into (up to 3), else 0
int loanShapeRootVars(uint32_t loan, VarDclNode **out);

// A shape loan: the borrow a call returned carries this loan of a place reached
// through a shared path that another holder may write by, into 'container', a
// struct that changes shape (reshape.h). The loan walk asks of every call made
// while it is held whether the call could reshape a container of that type:
// 'loanShapeCount' loans so far, 'loanShapeId' the i'th. A call that could
// is reported at once when the borrow is in flight ('loanShapeInFlight': an
// operand already walked waits for its call) or handed to the call itself
// (loanShapeNow), and otherwise made a pending conflict for each variable holding
// the loan (loanShapePend), which that variable's next use fires. 'why' is a
// ReshapeWhy, 'callee' the function called, for the message (NULL for a store, whose
// node is the place stored over).
//
// A reference narrowed into an enum's variant is such a loan too, into the enum
// itself, and freezes nothing ('loanShapeFrozen' says whether a loan does): a change
// of variant through its own name is for the shape check to report.
int loanExcludesWriters(uint32_t entry);
int loanShapeFrozen(uint32_t loan);
// A loan of what the caller lent through a parameter: frozen by the caller against its own
// names, not by this function against the names of the place in it
int loanShapeIsCaller(uint32_t loan);
// The place a set entry's loan borrows. And the loan of a method's receiver, whose method
// returned an element out of the receiver's own block ('ls[i]' of a list), so that a borrow the
// call carries is of that element and of nothing the receiver merely reaches
// (flowpath.c, pwElemView, pwHoldsUnwritten)
Place *loanPlaceOf(uint32_t entry);
void loanElemViewSet(uint32_t loan);
int loanElemView(uint32_t entry);
// Does the entry stand for what a caller lent through a parameter, what its own reference points at?
int loanIsCallerOwn(uint32_t entry);
void loanShapeSource(uint32_t loan, PathSet *holds);
// The 'mut' borrow held now of a place that one of 'holds' near loans borrows read-only
// (0 for none), and the note on a narrowed reference's loan that this is why it is followed
uint32_t loanMutAliasOf(PathSet *holds);
void loanShapeAliasBy(uint32_t loan, uint32_t alias);
// The same for a name narrowed by a test or a store: the held 'mut' borrow of the place,
// and the loan the name holds beside it (flowpath.c, pwNarrowName). 'repoint': that loan
// is of the reference variable itself, borrowed by 'alias', which loanIsRepoint says
uint32_t loanMutAliasAt(Place *pl);
uint32_t loanNarrowName(INode *site, Place *pl, uint32_t alias, int repoint);
int loanIsRepoint(uint32_t loan);
int loanIsExclusive(uint32_t entry);
void loanShapeMark(uint32_t loan, INode *container);
// A shape loan of what a call returned from behind a trait object: 'unseen' is the loan
// walk's own record of what the borrow may point at (flowpath.c, PwUnseen), or NULL
void loanUnseenSet(uint32_t loan, void *unseen);
void *loanUnseen(uint32_t loan);
// Is this a loan into a value that changes shape, marked so or marked once another
// name for it is met?
int loanShapeMayMark(uint32_t loan);

// Was the loan's borrow taken through a borrow of the variable 'var' itself?
int loanShapeWayBorrows(uint32_t loan, uint32_t var);
// Was the loan's view taken through the variable 'var' in any way (its own place, or its way's)?
int loanShapeThroughVar(uint32_t loan, uint32_t var);
// A view through a reference ('*r', '**m') not marked as it was made, marked for the shape
// check once the reference has another name: one loan, or each a value points at; and the
// call that says a variable's own storage is lent writably
void loanShapeRefView(uint32_t loan, INode *container);
void loanShapeRefViews(PathSet *holds, INode *container);
void loanShapeRefLent(uint32_t var);
// The write of a compound assignment, a use of its stand-in 'var' (flowpath.c,
// pwCompoundPlace): reports a pending change of shape or variant, and a move or a
// replacement of what the place was borrowed from (the move alone for a stand-in
// made for a plain borrow, PathVar.compound 2)
void loanUseCompound(uint32_t var, INode *usenode);
uint32_t loanShapeCount();
uint32_t loanShapeId(uint32_t i);
INode *loanShapeContainer(uint32_t loan);
// The struct holding the container as a field, where the borrow was taken through that field
// (a call asked whether it could reshape the container asks only whether it reaches this
// struct, or the container through a reference), else NULL
// 'byvalue': the container is held by that struct itself (the field is the container, not a reference
// to one), so it is not any other struct's field
void loanShapeOwnerSet(uint32_t loan, INode *owner, int byvalue);
INode *loanShapeOwner(uint32_t loan);
int loanShapeOwnerByValue(uint32_t loan);
// A view into a collection held by value deeper than the lent struct: the interned set (reshapeDirectIntern)
// of the collection and the structs holding it by value between, which only a reference or pointer at one reaches
void loanShapeDirectSet(uint32_t loan, INode **set);
INode **loanShapeDirect(uint32_t loan);
INode *loanShapeRootType(uint32_t loan, VarDclNode **var);
// The type of the expression the loan was made at (a borrow's reference type), or NULL
INode *loanSiteType(uint32_t loan);
// Is the loan of what the caller lent through a parameter, which has no place here?
int loanFromCaller(uint32_t loan);
// Make a loanMakeReach clone of such a loan an alias loan, which the shape check asks of
// every store and call, as it does one of this function's own
void loanReachAsAlias(uint32_t loan);
int loanShapeInFlight(uint32_t loan);
int loanShapeHeldElsewhere(uint32_t loan);
int loanShapeHeldElsewhereBut(uint32_t loan, INode *operand, VarDclNode *own);
int loanShapeSamePlace(uint32_t loan, Place *pl);
int loanShapeDisjoint(uint32_t loan, Place *pl);
// the borrow expression 'site', whose loan is in 'set', is of a place apart from the shape loan's
// (an argument that is a sibling field)
int loanShapeDisjointAt(uint32_t loan, PathSet *set, INode *site);
void loanShapeNow(INode *call, uint32_t loan, int why, Name *callee);
// A dying variable's own place is borrowed by a set entry it holds (a value borrowing what it owns),
// and the order its parts die in makes the borrow's reader run after what reshapes the place:
// refused (flowpath.c, pwSelfBorrowDeath)
int loanOwnPlace(uint32_t entry, uint32_t var);
void loanSelfDeath(INode *site, uint32_t entry, Name *reshaper, Name *reader);
void loanShapePend(INode *call, uint32_t loan, int why, Name *callee);

// Loans in flight: what the walked operands of a call or literal carry, until
// the call is made. A mark to pop back to, and one operand's loans pushed;
// 'reserved' is a two-phase receiver's own loan among them (0 for none).
uint32_t loanFlightMark();
void loanFlightPush(PathSet *carried, uint32_t reserved);
void loanFlightPop(uint32_t mark);
// The same, naming the operand whose loans they are, for a seam's message.
// Returns the entry, or LoanNoFlight where there is nothing to push
#define LoanNoFlight 0xffffffffu
uint32_t loanFlightPushOf(PathSet *carried, uint32_t reserved, INode *operand);
// A value held while a place is walked, which no access is checked against but
// for what a store then gives it
uint32_t loanFlightPushHeld(PathSet *held, INode *operand);

// The entries are 0 to loanFlightMark(). What one holds and its operand (or
// NULL), what a store into a variable it borrows gives it (pwLentGains), and
// all it was so given, or NULL: its builder adds that to the value it builds
PathSet *loanFlightHeld(uint32_t flight);
INode *loanFlightOperand(uint32_t flight);
void loanFlightGain(uint32_t flight, PathSet *gain);
PathSet *loanFlightGained(uint32_t flight);

// An access to a place while loans are in flight: one it conflicts with is
// reported at once (a reserved receiver's loan conflicts as a read-only one)
void loanFlightAccess(Place *pl, int access, INode *node);

// A two-phase receiver's loan activated at its call: reported at 'node' if its
// access conflicts with what another operand pushed since 'mark' carries
void loanFlightActivate(uint32_t mark, uint32_t receiver, int access, INode *node);

// Do two arguments of one call, carrying 'a' and 'b', give the callee two ways to one
// value, 'a' by a '&uni' it holds ('aholds') or one it points at ('abeyond')? Asked only
// where one may write and the other may write or is '&imm' ('frozen' for the latter);
// 'bbeyond' is 'b's 'abeyond'. Reported once at 'node', the later argument; 'anum' and
// 'bnum' count from 1, 0 being a receiver
// 'abeyond' and 'bbeyond' may carry PwWayHolds: the loans the argument carries give it ways its
// type does not show (loanArgHeld), and 'anum' or 'bnum' LoanArgFn is the function value called
// (row 1059)
#define LoanArgFn 0xFFFFFFFFu
int loanArgsTwice(PathSet *a, int aholds, int abeyond, PathSet *b, int bbeyond, int frozen, INode *node,
    uint32_t anum, uint32_t bnum);

// The PwWays the loans of 'set' give an argument carrying them: for a borrowed reference
// ('refarg'), those it holds further on
int loanArgHeld(PathSet *set, int refarg);

// Does the argument carrying 'set' hold its own borrow of a variable holding a '&uni' and another
// borrow through that reference? Reports at 'node' if so (row 1059)
int loanArgHoldsTwo(PathSet *set, int refarg, INode *node, uint32_t anum);

// A call handed a borrow through a shared 'mut' owner and an unmarked erased closure (row 1207):
// the loan 'set' carries that passes through one (0 if none), and the report, at 'node', with
// the argument numbers counted as loanArgsTwice's
uint32_t loanSharedView(PathSet *set);
void loanClosureArgReport(INode *node, uint32_t loan, uint32_t vnum, uint32_t cnum);

// GPU targets (flowGpu). A GPU's pointers are typed by the memory they point
// into, and SPIR-V's logical addressing, and WGSL, cannot choose one at run
// time (no select or phi of pointers), nor keep one in memory. Once every
// function is inlined, each borrow has one origin and its memory kind follows
// from it, so the walk refuses whatever would give a value more than one: a
// reference, or a value holding one, chosen at run time, of any kind. A choice
// is where paths meet and a value's near loans differ between them: an 'if'
// whose arms point at different places, reported at once; or a holder given
// different ones on paths that join, reported at its next use, as a pending
// conflict is, so a holder reassigned before it is used again is not one.
//
// Do the near loans of 'a' and 'b' differ? If so, 'la' is one of 'a''s that
// 'b' lacks, or any of 'a''s, and 'lb' the same of 'b' (0 where a set has none)
int loanNearApart(PathSet *a, PathSet *b, uint32_t *la, uint32_t *lb);

// The function the loan walk is in
FnDclNode *flowPathCurrentFn(void);

// True while a loan walk is running. The walk's state is one walk's, so a function
// whose body is checked meanwhile (a generic type first used by the walk checks its
// methods) must not be walked then: its walk is put off (shapeWalkDefer)
int flowPathWalking(void);

// A function's signature as written, from its name to the end of its result;
// false where its text is not to be had
int flowPathSigText(FnDclNode *fn, char *out, size_t size);

// Report the GPU refusals held (ErrorGpuRefChoice and ErrorGpuRefIndexed), those
// of a function 'reached' says a kernel reaches, and drop the rest. With no
// 'reached' (a compile that ends before generation), those not in core's own code
void loanGpuHeldFlush(int (*reached)(void *ctx, FnDclNode *fn), void *ctx);

// Report, at 'node', a value of an 'if', a 'match' or a block chosen at run
// time between where 'la' and 'lb' point
void loanChosen(INode *node, uint32_t la, uint32_t lb);

// A pending conflict for the holder 'holder', given where 'la' and 'lb' point
// on paths that joined: fired, as an ErrorGpuRefChoice, at its next use
uint32_t loanChosenPending(uint32_t holder, uint32_t la, uint32_t lb);

// Report, at 'node', an array or slice whose elements hold references indexed
// by a value known only at run time: logical addressing keeps no pointer in
// memory, so such an array must break into separate values, which only a
// literal index allows
void loanIndexedRefs(INode *node);

#endif
