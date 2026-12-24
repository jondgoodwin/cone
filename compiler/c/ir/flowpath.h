/** The path walk: flow state along each path, with joins
 * @file
 *
 * The existing flow walk (flow.c) keeps one running summary per function. This
 * walk keeps state per program point and per path: it forks at each 'if' arm and
 * each '&&'/'||' right operand, joins the arms by taking the union of what each
 * changed, deposits the state at a 'break' or 'continue' with the block it names,
 * and walks a loop body again until the state at its head stops growing. It is
 * read-only: it injects nothing and changes no node, so it may walk a loop body
 * twice. It runs after blockFlow, only on a function the gate marked
 * (FlowState.gate), and only when blockFlow reported no error.
 *
 * Its one client so far is borrow freezing (flowloan.c): the facts it keeps per
 * variable are the loans the variable may hold and the pending conflicts that
 * fire if the variable is used again. compiler/c/doc/phases/flow.md, "The loan
 * walk", is the note.
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef flowpath_h
#define flowpath_h

typedef struct FnDclNode FnDclNode;
typedef struct BlockNode BlockNode;

// A set of ids -- loans, or pending conflicts -- kept sorted and never changed
// once built, so that a path's state and the undo log can share one. NULL is the
// empty set.
typedef struct PathSet {
    uint32_t cnt;
    uint32_t ids[];
} PathSet;

PathSet *pathSetAdd(PathSet *set, uint32_t id);
PathSet *pathSetUnion(PathSet *a, PathSet *b);
int pathSetHas(PathSet *set, uint32_t id);
// Does a loan set hold the loan 'loan', near or far, with any tag (flowloan.h)?
int pathSetHasLoan(PathSet *set, uint32_t loan);

// A place: somewhere a value lives. A root variable, or what the root variable
// (a borrowed reference) points at, and a path of steps from it. Two places
// overlap when they share a root and one path is a prefix of the other, step by
// step: only two different fields are disjoint.
//
// A place is reached through a shared path when a reference on the way to it
// -- the borrowed reference its root is read through, or an owning reference
// a step dereferences -- may alias ('mut', 'ro', 'imm', 'opaq', 'mut1'), so
// that other references may reach it too. A place reached through none is
// reached as 'uni': a local, or through 'uni' references only.
#define PlaceMaxSteps 6
typedef struct {
    uint32_t var;       // the root variable's index in the walk
    uint8_t deref;      // 1: the root is what that variable, a borrowed reference, points at
    uint8_t nsteps;     // A path longer than PlaceMaxSteps is cut short, which only overlaps more
    uint8_t shared;     // 1: reached through a shared path
    uint8_t sharedlen;  // then, how many steps lead to the first reference that may alias (0: the root's)
    uint8_t shwrite;    // 1: some reference on the way may alias and is not 'imm' (pwMayAliasWritten),
                        // so another holder may change what the place is in; a collection's block may move
    uint8_t uniway;     // the borrowed reference the root is read through is 'uni', but was itself read from
                        // where another holder may write ('**o', 'o' an 'Rc[mut, &uni T]'; '**m'): what it
                        // points at is not reached by one name. Asked by the shape check only: it changes
                        // no loan's kind and no freezing
    uint8_t owned;     // nonzero (1 + the index of the last such step, loanShapeDisjoint): a step dereferences an owning reference others may own too ('Rc'), so
                        // the place may outlive its root variable
    uint8_t ownwrite;   // a step dereferences an owning reference others may own and write through ('Rc[mut]'), with
                        // no borrowed reference read since: what another holder may free
    uint8_t far;        // deref: the reference was itself read through a borrowed one ('**pp',
                        // '*r.g'), so the root stands for anything a borrow or more past where
                        // the variable points (flowloan.h, LoanFar)
    uintptr_t steps[PlaceMaxSteps];
    INode *use;         // the name use of the root variable, where a use of it is reported
    INode *ownertype;   // the type of the last owning reference ('Uni', 'Rc', ...) a step dereferenced on the way,
                        // whose value the place is in; NULL where none was. A borrow of the place is into
                        // what that owner frees when it is stored over (reshape.h, reshapeOwnerCont)
    INode *referent;    // deref: the type the root variable, read itself as the reference, points
                        // at; NULL when the reference was read from a part of it
    StructNode *slotted; // A struct declaring lifetimes whose field the path's first step is, where
                        // the root variable's loans are tagged by its slots (flowloan.h); else NULL
    uint32_t slots;     // then, the slots of that field (lifeFieldSlots)
    uint32_t ownslots;  // past a reference read from such a field ('far'): the reference's own slots, which a
                        // borrow of what it points at keeps beside 'slots', what the pointee holds
    uint32_t narrow;    // reached by a member of the variant named on a narrowed name: its stand-in (pwNarrowName), else 0
    PathSet *kept;      // the loans of each writing borrow dereferenced where it is written on the way here
                        // ('*&uni x', '*&mut x'), which a view of the place holds too (pwDeref); else NULL
    uintptr_t via;      // deref: the first step (a field's name) of the path the reference was read from
                        // ('*t.y': 'y'; the steps are not kept past a dereference), else 0 (row 1046)
} Place;
// A step is a field's name (a Name pointer, so even), a tuple element's index
// ((n << 2) | 2), an element of an array (any index: all overlap), or a
// dereference of an owning reference
#define PlaceStepElem  ((uintptr_t)1)
#define PlaceStepDeref ((uintptr_t)3)
// A member of a 'unionc', a C-style union: every member is this one step, as they
// share their storage
#define PlaceStepUnion ((uintptr_t)5)

// What an expression does to a place
enum PathAccess {
    AccessRead,         // a copy out
    AccessBorrow,       // a read-only borrow others may change under ('&', '&ro')
    AccessBorrowImm,    // a borrow promising the value never changes ('&imm')
    AccessBorrowMut,    // a borrow that may write, and may alias ('&mut', '&mut1')
    AccessBorrowUni,    // a borrow that may write, the only one ('&uni')
    AccessBorrowOpaq,   // an '&opaq' borrow: its address only
    AccessWrite,        // a store into it, or an operator that changes it in place
    AccessMove,         // a move-typed value taken to a new holder
    AccessReplace,      // the whole root stored over, its old value released or finalized
    AccessEnd,          // the root leaves its scope
    AccessSeam,         // a seam ('await'): every borrow that is not global ends there
    AccessYield,        // a generator's seam ('yield'): every borrow of its own ground ends there
};

// What a variable the drop-flag client tracks may hold on the paths reaching a
// point: a set of these bits (flowdrop.c). 0 is a variable not in scope.
enum DropState {
    DropWhole = 0x1,    // its whole value
    DropHollow = 0x2,   // a sole owner some of whose referent moved out
    DropUninit = 0x4,   // nothing: never given a value
    DropMoved = 0x8,    // nothing: moved out
};

// One variable the walk has met, and its facts on the current path
typedef struct {
    VarDclNode *var;
    PathSet *holds;     // the loans it may hold here
    PathSet *pending;   // the pending conflicts a use of it fires
    uint32_t loans;     // the first loan rooted at it (flowloan.c), 0 for none
    uint32_t xstamp;    // scratch: gathering a delta
    uint32_t jstamp;    // scratch: a join
    uint32_t jcnt;
    PathSet *jholds;
    PathSet *jpending;
    PathSet *jfirst;    // scratch: a join on a GPU target, what the first path gives it
    uint32_t jla;       // scratch: a join on a GPU target, a loan of each of two paths that differ
    uint32_t jlb;
    uint8_t japart;     // scratch: a join on a GPU target, two paths gave it different places
    uint8_t holder;    // its type carries a borrow, so it may hold a loan
    uint8_t temp;       // a temporary's stand-in (TempNode.walkvar), ending with its statement
    uint8_t state;     // drop-flag client: what it may hold here (DropState bits)
    uint32_t hmask;     // drop-flag client: while it may be hollow, the moves that may have hollowed it here (flowdrop.c, dropHollowBit)
    uint32_t jhmask;    // scratch: a join
    uint8_t jstate;     // scratch: a join
    uint8_t tracked;    // drop-flag client: its state is followed (flowDropTracked)
    uint8_t dies;       // drop-flag client: it has something to do as it dies (itypeNeedsFinal)
    uint8_t flagged;    // drop-flag client: its state differs by path at a release
    uint8_t partmix;    // drop-flag client: paths hollowed it by different parts and joined (VarPartFlag)
    uint8_t jh;         // scratch: a join, a hollow path met
    uint32_t jm1;       // scratch: a join, the first hollow path's moves
    uint8_t initing;    // its initializer is being walked: it holds no value yet
    uint8_t hascand;    // a read of it is a candidate for its last use (RefCountNode.cand): a move of it may be undone
    void *lastcand;     // the RefCountNode of the candidate that last moved it on the walk, which the next read of it fails
    VarDclNode *guardname; // a lock's hidden guard: the variable the writer named that held a borrow through it
    uint32_t narrow;    // a name narrowed by a test or a store: its stand-in's index (pwNarrowName), else 0
    uint8_t narrowed;   // it is such a stand-in, bearing the name it stands for
    uint8_t compound;   // it is the stand-in for the place a compound assignment writes (pwCompoundPlace); 2: moves alone pend
    uint8_t indexed;    // it is the stand-in for the place an index picks from (pwIndexStandIn)
    uint8_t swapped;    // ... or for one side of a swap, while the other side is made (pwSwap)
    uint8_t guardlive;  // a match guard's binding whose arm binds the same name and uses it: it is used as the guard ends (pwGuardArm)
    PathSet *handed;    // a parameter: the loans stored past its own storage, which the caller reads after (pwHandedBack)
    uint32_t viaparm;   // a local copy of a shared owner a parameter (or another such copy) holds: that parameter's index, so a store through the copy is a store through the parameter (pwHandedOwned)
} PathVar;

// The variables the current walk has met, by index; index 0 is unused
extern PathVar *pathVars;

// Change a variable's facts on the current path, recording the old ones so a
// fork can undo them
void pathSetFacts(uint32_t var, PathSet *holds, PathSet *pending);
// The same for its drop state
void pathSetState(uint32_t var, uint8_t state);
// The same for the moves that may have hollowed it (the bits dropHollowBit gives)
void pathSetHollowMask(uint32_t var, uint32_t hmask);

// Grow a buffer the walk keeps from one function to the next: twice the room,
// from the compiler's arena (a buffer freshly grown from the system costs a
// compile more, in first touches, than the walk does)
void *pathGrow(void *buf, uint32_t *cap, size_t size);

// Walk a function's body (after blockFlow), if the gate marked it: with borrow
// freezing ('loans') for the loan gate, with drop flags ('drops') for the drop
// gate (FlowState.dropgate), or both in one walk. 'seams' says it holds an
// 'await', so its operands are walked in the order a seam gives them
// (awaitOrder)
void flowPathWalk(FnDclNode *fndcl, int loans, int drops, int seams);

// May 'call', of signature 'sig' (NULL for a function value's), store through
// another of its arguments what the argument at 'i' reaches: is another one a
// writable way to something that can hold a borrow? Asked by the types
int flowCallMayStore(FnCallNode *call, FnSigNode *sig, uint32_t i);

// Set while the walks that waited are made at the end of type check
// (shapeWalkDeferred): nothing is checked later, so a verdict that leans on
// something not checked yet is final, taken as yes. A walk made earlier
// withholds such a verdict and sets 'flowShapeRetry', which asks its caller to
// queue it to be made again then (reshape.h)
extern int flowWalkFinal;
extern int flowShapeRetry;

// The folder of the compile's root file, with its last separator: a function
// of a file under it belongs to the package being compiled, one outside it to
// a package this one imported (WarnLifetimeTie is raised for the first only)
extern char *flowOwnDir;

// The method a call calls, when its first argument is the method's receiver (else NULL)
FnDclNode *flowCallMethod(FnCallNode *call);

// Can borrows of two different fields of the local 'var' (or of the whole, 'fa' or 'fb' 0, and a
// field that holds no '&uni') be told apart where a call is handed both: the local holds each
// '&uni' by value, so no other field reaches what it points at (row 1046)
int pwFieldsApart(uint32_t var, uintptr_t fa, uintptr_t fb);

// The borrowed references that write, or that promise no change, which a value of a type
// may hand a callee. A '&' ('ro') promises neither and is not counted
enum PwWays {
    PwWayWrites = 1,    // it holds a borrowed reference that may write
    PwWayUni = 2,       // it holds a '&uni'
    PwWayBeyond = 4,    // such a reference it holds, or an '&imm', points at what holds a '&uni', at any depth
    PwWayImm = 8,       // it holds an '&imm' borrow, written so or by default ('&str')
    PwWayHolds = 16,    // the loans a value carries give ways its type does not show (row 1059)
};

// The ways a value of 'type' may hand a callee (PwWays)
int pwTypeWays(INode *type);

// Print the walk's tallies for -V 2
void flowPathPrint();

// A variable in scope at the seam 'seam' is used after it, before it is
// stored over whole: what it holds there is needed past the seam (flowloan.c,
// a seam's live mark fired)
void pathSeamLive(INode *seam, uint32_t var);

// A candidate for a counted variable's last use (RefCountNode.cand) fails: a
// read of the variable meets the state its move left (pathCandFail), or a live
// borrow of it conflicts with the move (pathCandFailAccess). True when that
// settles the matter, and the walk is made again without it
int pathCandFail(uint32_t var, uint8_t state);
int pathCandFailAccess(INode *access);
extern uint32_t pathCandNew;

#endif
