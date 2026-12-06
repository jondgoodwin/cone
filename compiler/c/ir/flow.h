/** The Data Flow analysis pass whose purpose is to:

 * - Drop and free (or de-alias) variables at the end of their declared scope.
 * - Allow unique references to (conditionally) "escape" their current scope,
     thereby delaying when to drop and free/de-alias them.
 * - Track when copies (aliases) are made of a reference
 * - Ensure that lifetime-constrained borrowed references always outlive their containers.
 * - Deactivate variable bindings as a result of "move" semantics or
 *   for the lifetime of their borrowed references.
 * - Enforce reference (and variable) mutability and aliasing permissions
 * - Track whether every variable has been initialized and used
 *
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef flow_h
#define flow_h

typedef struct VarDclNode VarDclNode;
typedef struct FnSigNode FnSigNode;
typedef struct BlockNode BlockNode;

// Why a function would need a walk that follows borrows along each path: the
// gate, set as the walk meets each trigger; fnDclTypeCheck reads it, -V 2 counts it.
enum FlowGate {
    FlowGateHolder = 0x1,   // a local declared, assigned or swapped whose type carries a borrow
    FlowGateResult = 0x2,   // a value a scope hands out carrying a borrow, a bare borrowed reference too
    FlowGateStore  = 0x4,   // a call with a '&mut X' argument, X carrying a borrow, or a struct holding
                            // such a writable borrow, beside another argument carrying one; or a literal
                            // of two such values (flowGateJoinAsk)
    FlowGateInCall = 0x8,   // a variable named or stored over while an operand's borrow of it waits for its call
                            // or literal, or the temporary of a '<-' with several entries keeps it
    FlowGateBoxed  = 0x10,  // a value whose type carries a borrow converted to an owning virtual reference
    FlowGateShape  = 0x20,  // a method call lending a borrow of a value that may change shape (a list, a string)
                            // reached through a reference, transient or not, in a function that also makes a
                            // call with a writable argument: that call could reshape it by another name
                            // (reshape.h). The bodies of the functions called are checked before its walk
    FlowGateStatic = 0x40,  // a struct or variant literal giving a value carrying a borrow to a field whose
                            // type holds only ''static' borrows: the loan walk checks its loans are global
};

// How many operands' borrows the gate remembers waiting at once; past that,
// the function is gated
#define FlowInflightMax 8

// Context used across the data flow pass for a specific function/method
typedef struct FlowState {
    FnSigNode *fnsig;    // The type signature of the function we are within
    int16_t scope;      // Current block scope (2 = main block)
    uint16_t gate;      // FlowGate bits found so far
    uint16_t inflightcnt;   // How many of 'inflight' are in use
    uint8_t dropgate;   // 1: some variable's state may differ by path, so the path walk decides its drops
    uint8_t jumped;     // Set by blockFlow and ifFlow: every path through the block or 'if' jumped away
    uint8_t shapelend;  // FlowGateShape: a method lending a borrow of a value that may change shape was met
    uint8_t shapewrite; // FlowGateShape: a call with a writable argument was met
    uint8_t shapeglobal;    // FlowGateShape: the borrow was lent from a 'var' global, which any call may write
    uint8_t inflightkeep;   // FlowGateInCall: the call or literal about to be walked is an operand whose value
                            // may carry a borrow, so what its own operands lend waits for the one around it too
    uint8_t narrowname; // FlowGateShape: a test or a store narrowed a name itself (pwNarrowName)
    uint8_t intrinsic;  // The function is an '@intrinsic' (a fallback body), which may move a value out through a raw pointer
    Nodes *awaits;     // Each 'await' the walk met, a seam the loan walk applies its rules to, or NULL
    Nodes *hollowvars; // Each variable the walk has hollowed (VarHollow), for the seams that find it so, or NULL
    Nodes *yields;     // Each 'yield' the walk met, a generator's seam the loan walk applies its rules to, or NULL
    VarDclNode *stepin; // A two-way generator's 'next' parameter, which the call resuming each 'yield' brings afresh, or NULL
    VarDclNode *inflight[FlowInflightMax];  // The variable each waiting operand's borrow is of
} FlowState;

// The walk's conditional depth: how many 'if' arms, later 'else if' conditions,
// right operands of '&&' or '||', and loop bodies enclose the node being
// walked. A variable records it as it is declared (VarDclNode.flowdepth); a
// tracked variable changed deeper than that may differ by path (flowDropNote).
extern uint16_t flowDepth;

// A function's walk begins: its depth, its state log
void flowFnBegin(FlowState *fstate);

// The main walk's variable flags change only through this, which logs the old
// ones so that an 'if' can walk each arm from the same state and join them
void flowVarSetFlags(VarDclNode *var, uint16_t flags, Nodes *hollowed);
uint32_t flowVarLogMark();
uint32_t flowVarLogPos();
// What one path changed since 'mark', and undoing it
typedef struct FlowVarPath FlowVarPath;
FlowVarPath *flowVarPathTake(uint32_t mark, FlowVarPath *next);
void flowVarRollback(uint32_t mark);
// Join the paths that went on after the fork -- 'npaths' of them, those that
// changed nothing left out of 'paths' -- into the state at the fork
void flowVarJoin(FlowVarPath *paths, uint32_t npaths);
// A loop's body is being walked: each 'break' or 'continue' to it ends its path
// there, and hands the loop the state it leaves (flowLoopJump: 0 when 'target'
// is no loop being walked, and the path goes on). At the loop's end the breaks'
// states are joined into the state after the loop, a variable a break's path did
// not write taking the head's state: the entry's, the continues' and the body's
// end's, when 'bodylive' says it is reached
void flowLoopBegin(BlockNode *loop);
int flowLoopJump(BlockNode *target, int iscontinue);
void flowLoopEnd(int bodylive);

// Is this variable one whose state the path walk follows for drop flags: a local
// or a parameter whose value moves or has something to do as it dies?
int flowDropTracked(VarDclNode *var);
// A local declared without a value is tracked whatever its type
void flowDropTrackUninit(VarDclNode *var);
// Is this type certainly one whose value has nothing to do as it dies, by a
// look at what it names: a number or void? Anything else is asked.
int flowNoDeath(INode *type);
// A tracked variable's state changed here: if deeper than its declaration, the
// function's drops are the path walk's to decide
void flowDropNote(FlowState *fstate, VarDclNode *var);
extern FlowState *flowCurrent;

// The variable at the root of an assignment target that is part of a local's
// own value -- a field, a tuple element, an array element, however deep -- or
// NULL when the target is reached through a reference or a pointer, or is the
// variable itself
VarDclNode *flowLvalRootVar(INode *lval);

// The variable that owns a variable's value: itself, or for a match's binding,
// the matched value's variable
VarDclNode *flowDropOwner(VarDclNode *var);

// Append to 'varlist' what the death of 'var' at a scope's end does, when it
// holds its whole value ('whole'), or is hollowed ('hollow', listing the moves
// that hollowed it beside 'extra'). 'dropat' positions a drop call. 'test' wraps
// each release in a DropFlagNode, so that it runs only when the variable's drop
// flag says it holds that.
void flowVarRelease(VarDclNode *var, INode *dropat, int whole, int hollow, Nodes *hollowed, Nodes *extra,
    int test, Nodes **varlist);

// Is this variable's value the one a scope hands back (exempting it from the
// scope's release)? 'hollow' gathers a part handed back out of what it owns.
int flowIsScopeResultOf(INode *retexp, VarDclNode *varnode, Nodes **hollow);

// Does the scope being left (its variables from 'startpos' up) hand one of
// them back whole as 'retexp', exempt from its release?
int flowScopeHandsBack(size_t startpos, INode *retexp);

// Start the flow state for a function with this signature
void flowStateInit(FlowState *fstate, FnSigNode *fnsig);

// The gate's triggers are inline tests in flowgate.h, which read node types
// and so follow every node header; these are the questions they ask out of
// line, once the quick test says the answer may matter

// Set for -V 2, to ask every trigger and count each; otherwise the first one
// found settles the gate
extern int flowGateCountAll;

// Set for a GPU target (a SPIR-V triple), which can type no pointer chosen
// at run time or kept in memory: every function is walked for loans, and the
// walk refuses those shapes (flowloan.h, "GPU targets")
extern int flowGpu;

// Whether a node is in GPU code the refusal of what a GPU lacks reads: any
// code of a GPU compile except core's own source, which is written with the
// owners and the allocator a kernel is refused
int flowGpuRefuses(INode *node);

// Whether a call of this function, taking this many arguments, is to code a
// GPU has none of: a function defined elsewhere ('extern') that is neither
// core's own nor the C library's math. The message names the function ('%s')
int flowGpuExternRefused(FnDclNode *callee, unsigned nargs);
extern const char *flowGpuExternMsg;

// Whether a C symbol taking this many arguments is a C library math function
// a GPU lowers to its own instruction (the generator's table, genllvm/genlgpu.c).
// A call of any other function defined elsewhere is refused in GPU code
int genlGpuIsMathSymbol(const char *symbol, unsigned nargs);

// A value a return, break or block end hands out has this type
void flowGateResultAsk(FlowState *fstate, INode *type);
// A call of two or more arguments has one that is a borrowed reference
void flowGateCallAsk(FlowState *fstate, Nodes *args);
// An operand just walked may be a borrow
void flowGateOperandAsk(FlowState *fstate, INode *operand);
// A place is stored over while operands' borrows wait
void flowGateStoredAsk(FlowState *fstate, INode *place);
// A conversion may make an owning virtual reference of a value holding a borrow
void flowGateBoxedAsk(FlowState *fstate, INode *cast);
// A literal may give a field holding only ''static' borrows a value holding one
void flowGateStaticAsk(FlowState *fstate, INode *lit, uint32_t i, INode *val);
// A literal of two or more values that may hold borrows, one a way to store
void flowGateJoinAsk(FlowState *fstate, Nodes *elems);
// A call returns a borrow and may be a method lending from a value that changes shape
void flowGateShapeAsk(FlowState *fstate, INode *call);
// A call with a writable argument
void flowGateShapeWrite(FlowState *fstate, Nodes *args);
// The temporary a compound assignment's store writes through ('x += e' is
// '{let tmp = &mut x; *tmp = *tmp + e}'), or NULL for any other store
VarDclNode *flowCompoundTemp(INode *lval);
// The use of the local in whose own storage the place that temporary was made
// for lies, or NULL where it is reached through a reference
struct NameUseNode *flowCompoundLocal(VarDclNode *tmp);
// Walk the value of an assignment, refusing a compound one whose right side
// moves the variable holding its place
void flowAssignValue(FlowState *fstate, INode *lval, INode **rvalp);
// A call is lent what an owner a 'var' global may also hold points at
void flowGateGlobalOwner(FlowState *fstate, Nodes *args);
// A call with an argument that may be lent from behind an owner (flowgate.h, flowGateLent)
struct FnCallNode;
void flowGateLentCall(FlowState *fstate, struct FnCallNode *call);
// A call of another module's function handed a borrow of a 'var' global that is not that module's
// (sets *cont to the borrowed type); the walk passes what each argument carries, the gate NULL
struct PathSet;
int flowGateGlobalHanded(struct FnCallNode *call, struct PathSet **argsets, INode **cont);
// Operands of a call or literal one of which may be a borrow a call returned, held
// while the others are made (flowgate.h, flowGateHeld)
void flowGateHeldAsk(FlowState *fstate, Nodes *operands, int call);
// A store, which may be the one that ends a compound assignment through a temporary
void flowGateCompound(FlowState *fstate, INode *lval, INode *rval);
// An index of a place, whose address is made before the index is
void flowGateIndex(FlowState *fstate, INode *index);
// Walk the indexes of a place read or borrowed, refusing one that moves the
// variable holding what it indexes
void flowIndexArgs(FlowState *fstate, struct FnCallNode *index);
// A swap, whose left side's address is made before the right side is
void flowGateSwap(FlowState *fstate, INode *lval, INode *rval);
// Does making this value do no more than read?
int flowGateOnlyReads(INode *node);
// A call's or literal's operands are about to be walked: whether it is itself an
// operand whose value may carry a borrow (flowGateOperandNext), read once and cleared
static inline uint8_t flowGateOperandsKeep(FlowState *fstate) {
    uint8_t keep = fstate->inflightkeep;
    fstate->inflightkeep = 0;
    return keep;
}
// Its operands were walked: what they lend stops waiting, unless its own value
// may carry one of those borrows into the operands after it ('keep'): an argument
// whose value is a borrow into a source ('s.view()', 'first(&mut b)') keeps that
// source borrowed through the later arguments and the call they are made for
#define flowGateOperandsEnd(fstate, mark, keep) \
    do { if (!(keep)) (fstate)->inflightcnt = (mark); } while (0)

// A variable is named while an operand's borrow waits: gate trigger when it is
// the one borrowed. Called only when 'inflightcnt' is not zero.
void flowGateUse(FlowState *fstate, VarDclNode *var);

// Tally a function's gate once its walk is done, and print the tallies (-V 2)
void flowGateCount(FlowState *fstate);
void flowGatePrint();

// Perform data flow analysis on a node whose value we intend to load
// At minimum, we check that it is a valid, readable value
// copyflag indicates whether value is to be copied or moved
// If copied, we may need to alias it. If moved, we may have to deactivate its source.
void flowLoadValue(FlowState *fstate, INode **nodep);

// Load a reference that a value is about to be read through, and refuse the
// read when the reference's permission grants none
void flowLoadThroughRef(FlowState *fstate, INode **refp);

// An initializer's 'self: &new' (doc/manual/rec-methods.html#initfinal). It is reached
// only through itself -- '*self', a field, a method called on it -- and only
// once '*self = value' has filled it on every path; the init returns only once
// it is filled. 'flowThroughSelf' is set while a use through it is walked, so
// that nameuseFlow refuses every other use, which would let it escape.
// The variable an expression names when it is an init's 'self', or NULL
VarDclNode *flowNewSelf(INode *node);
// Is a variable an init's 'self: &new'?
int flowNewSelfVar(VarDclNode *var);
extern int flowThroughSelf;
// Walk a use through 'self' (its node at 'selfp'), refused before it is filled
void flowNewSelfThrough(FlowState *fstate, INode **selfp);
// '*self = value' in an init: the store that fills it, when it is not filled
// yet. Returns 1 when 'lval' is that store's target, which then holds no value
// to finalize.
int flowNewSelfFill(INode *lval);
// The init returns here: refused unless 'self' is filled
void flowNewSelfReturn(FlowState *fstate, INode *at);

// Add a just declared variable to the data flow stack
void flowAddVar(VarDclNode *varnode);

// A borrow of 'place' was walked: note it on the variable whose storage holds
// the place, and whether it may write there (VarFlowLend)
void flowLendNote(INode *place, int writable);
// Does a borrow grant a permission that may write (any but 'imm' and 'ro')?
int flowLendWritable(INode *borrow);

// Start a new scope
size_t flowScopePush();

// Create de-alias list of all own/Rc reference variables, except var found in retexp
// 'lexnode' positions an injected drop call where there is no retexp to position it on
void flowScopeDealias(size_t pos, Nodes **varlist, INode *retexp, INode *lexnode);
// Back out of current scope
void flowScopePop(size_t pos);

// Reference-count node: wraps an expression that yields a counted reference and
// adds 'amt' holders to its count when evaluated. Injected by flow analysis,
// never parsed; generation lowers it to the count adjustment.
typedef struct {
    IExpNodeHdr;
    INode *exp;
    int16_t *counts;   // points to array of counts. NULL if not tuple
    int16_t amt;       // count nbr if not a tuple, # of counts if tuple
    uint8_t cand;      // a local's or parameter's read that may be its last use (RefCand...), see flowHandleMoveOrCopyLast
} RefCountNode;

// RefCountNode.cand: a kept read of a whole counted local or parameter, handed to a new holder, is a
// candidate to be that variable's last use, and so a move. The path walk decides (flowpath.c); a
// candidate never confirmed stays the counted copy it is
enum {
    RefCandNone = 0,
    RefCandOpen = 1,        // asked, not decided
    RefCandFailed = 2,      // some path reads the variable again, or a live borrow of it conflicts: stays a copy
    RefCandMoved = 3,       // decided: the node was removed and the name use marked FlagMoveOut
};

// Hollow release: 'var' holds a sole owning reference whose referent, or an
// element of it, was moved out, and this releases it without what moved.
// 'moved' holds each move-source expression that took one out; walked inwards, each
// reaches 'var'. Injected by flow analysis, never parsed: into a scope's
// release list with 'exp' NULL, and around the value a reassignment stores into
// such a variable, where the old value is released after 'exp' is evaluated,
// just as genlStore releases a whole one.
typedef struct {
    IExpNodeHdr;
    INode *exp;
    VarDclNode *var;
    Nodes *moved;
    uint8_t test;       // 1: release only when the variable's drop flag says it is hollow
} HollowNode;

// A release that runs only when 'var''s drop flag holds 'state' (a
// DropFlagState): a variable whose state differs by path, at a scope's end.
// Injected into a release list by the path walk's drop-flag client
// (flowdrop.c), never parsed.
typedef struct {
    IExpNodeHdr;
    INode *release;
    VarDclNode *var;
    uint8_t state;
} DropFlagNode;

// A statement giving a lock's guard back before its scope ends (the path walk,
// flowpath.c, "A lock's guard gives its lock back at the last use of its
// borrow"): a DropFlagNode flagged FlagLockGive with no 'release' of its own,
// which releases 'guard' if its drop flag says it holds its value, and says it
// no longer does. 'at' positions it.
INode *flowLockGive(VarDclNode *guard, INode *at);

// A temporary: the value of an expression nothing takes -- not bound to a
// variable, stored, passed by value, handed back or moved -- whose death does
// something (itypeNeedsFinal), or which a borrow points at, whatever its type.
// Injected by flow analysis round the expression, at the place its value is
// read or thrown away (flowTempRead), or borrowed (flowTempBorrowed); generation
// keeps the value in a slot of its own and finalizes it, newest first, at the
// end of the statement that made it, or of the 'if' or 'while' condition, or
// of the right operand of '&&' or '||', that made it.
// A borrow of it may not be used once it is gone: the loan walk roots a borrow
// of it in 'walkvar', a stand-in variable that ends where it dies
// (flowpath.c), so a variable holding the borrow and used later is refused.
// 'moved' holds each move-source expression that took its referent, or an
// element of it, out through it, as a HollowNode's does: it is released
// hollow. 'kept' says it is never finalized by its statement: a value moved
// out of it by value left it with a hole, as a local array is left when an
// element moves out of it, or an extending borrow made it a hidden local of
// its block (varDclExtend). 'takes' says its value was moved or copied into it
// from a source (a branch's or a block's value, a tuple literal's elements), so
// the loan walk walks that value as a move.
typedef struct {
    IExpNodeHdr;
    INode *exp;
    Nodes *moved;
    VarDclNode *walkvar;
    uint8_t kept;
    uint8_t takes;
} TempNode;

// Wrap the expression at 'nodep', whose value is read or thrown away here, in
// a TempNode when it is a temporary whose death does something
void flowTempRead(INode **nodep);
// The same for the base of an assignment's target, when it is such a value
void flowTempTarget(INode **nodep);
// Wrap the expression at 'nodep', a value a borrow points at ('&make()',
// '&make().x'), in a TempNode whatever its type: the borrow needs it kept in a
// slot, and the loan walk a root to end with its statement. One whose death
// does nothing is 'kept', as nothing finalizes it.
void flowTempBorrowed(INode **nodep);
// Does this expression give what a store left in its target (an ordinary or compound assignment)?
int flowGivesStored(INode *node);

// What a drop flag holds at run time: which value, if any, its variable holds
enum DropFlagState {
    DropFlagEmpty = 0,  // nothing: never given a value, or moved out
    DropFlagWhole = 1,  // its whole value
    DropFlagHollow = 2, // a sole owner some of whose referent moved out
};

// The local variable holding an owning reference that 'ref' names, or NULL
VarDclNode *flowOwningLocal(INode *ref);

// The matched value a match binds this variable to, or NULL: such a variable
// is the matched value under its variant's name, and owns nothing itself
INode *flowMatchBound(INode *var);
// Does a match's binding name the matched value's own storage (a binding by value)?
int flowMatchInPlace(VarDclNode *var);

// A hollow release of a hollowed variable, for the moves that hollowed it so far
HollowNode *flowNewHollow(VarDclNode *var);

// Handle when moving or copying a value to a new destination
void flowHandleMoveOrCopy(INode **nodep);

// As flowHandleMoveOrCopy, for a value handed to one new holder (a call's argument, an initializer, a
// single assignment's value, an allocation's value, a struct literal's field): a kept read of a whole
// counted local or parameter is also a candidate for the variable's last use, which the path walk may
// turn into a move
void flowHandleMoveOrCopyLast(INode **nodep);

// Does taking this value move something: by its type, or by the type of a value a
// block or an 'if' may hand back
int flowValueMoves(INode *node);

// Deactivate the source of a value moved to a new holder (or say the move is illegal)
void flowHandleMove(INode *node);

// Refuse a move-typed result a scope hands back when its source does not own it
void flowResultMove(INode *node);

// Does this expression still hold its value after it is read?
int flowIsLvalRead(INode *node);
// Does a place still hold this expression's value once it is read: an lvalue,
// or an assignment, whose target keeps what it stored?
int flowIsKeptRead(INode *node);

// Does this cast hand on what its operand holds: a recast, or a conversion
// into an owning virtual reference, which carries the operand's owner?
int flowCastCarries(INode *cast);

// If needed, inject a reference-count node for Rc references, adjusting the count by amt
void flowInjectRefCountAmt(INode **nodep, int16_t amt);
// The same, adding one holder
void flowInjectRefCount(INode **nodep);

// Is this type a counted (Rc) reference, single or virtual?
int flowIsRcRef(INode *type);

// Does a copy of a value of this type -- a struct, an enum, a tuple, an array --
// add a holder to a counted reference its death releases? And does this
// variant hold one its enum's drop releases?
int flowHeldCounted(INode *type);
int flowVariantHeldCounted(INode *variant);

// Is this type an owning reference into a region, single or virtual, or a
// tuple carrying one: what a store releases before it overwrites?
int flowIsOwningType(INode *type);

#endif
