/** Which types change shape, read from their methods
 *
 * A borrow of an element of a value that may change shape (a list, a string, a
 * dictionary) points into storage that a change can move or free. The loan walk
 * freezes the path such a borrow was reached through, even a shared one
 * (flowpath.c, pwCall). This says which types those are.
 *
 * A type declaring none of 'ShapeChanging', 'NoLoanMut' and 'NoLoanRead' is
 * shape-changing when BOTH hold of its methods:
 * - one of them takes a writable 'self' and, in its own body or in anything it
 *   calls, writes a place that holds storage: a raw pointer, or a value holding
 *   one or an owning reference (a pointer field, or a field that is itself a
 *   list); or hands such a place's pointer to code the compiler cannot see; and
 * - one of them returns a borrow (itypeCarriesBorrow).
 * Writing a number field (a cursor advancing, a count) reshapes no storage, and
 * writing an element through the pointer moves nothing.
 *
 * An enum is shape-changing when a variant holds more than the fields the variants
 * share, whatever its methods do (those declared on it are copied into its variants):
 * a reference narrowed into a variant is a borrow into it, and storing another variant
 * over the value rereads the same bytes as other types (reshape.h).
 *
 * A free function of the type's own module that takes it by reference counts as a
 * method does: it is a lender when it returns a borrow, a writer when it takes the
 * type writable and writes such a place through that parameter. The search is
 * bound to that module: another module reaches the type only through its public
 * methods, read here, and its public fields. Generic functions and generic types'
 * free functions are not read.
 *
 * Code the compiler cannot see counts as writing: an 'extern' function, a
 * virtual call, a function pointer, and a function of another package whose
 * body its include file left out. That last case is decided once, where the
 * body is visible: a package's include file records each of its types the
 * compiler found shape-changing by writing 'ShapeChanging' into the type's 'is'
 * list (incfile.c), and an importer takes a type from an include file as that
 * file says, found or not.
 *
 * A type may declare 'ShapeChanging' itself. That only asserts what the compiler
 * finds: a type declaring it that the compiler does not find so is refused
 * (ErrorShapeMark), so the declaration and the methods cannot drift apart.
 *
 * The answer is read from the bodies of the type's methods, and type check is
 * demand-driven, so a body may not be checked yet when the loan walk of another
 * function asks. The walk then waits (shapeWalkReady, shapeWalkDefer), and is
 * made at the end of type check (shapeWalkDeferred).
 *
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef shapeinfer_h
#define shapeinfer_h

// Is a value of this type taken to change shape: declared so, or found so?
// An answer not settled yet is taken as yes.
int shapeChanging(StructNode *st);

// Is this type a collection, holding what it holds in a block of its own: a type that changes
// shape and is no enum? Asked where a yes accepts (reshape.c, reshapeBeyondOwn), so an answer
// not settled yet is taken as no, and the walk is asked to be made again (shapeUnsettled)
int shapeCollection(StructNode *st);

// Is this the type of a place whose store frees storage a borrow may point into: a type that
// changes shape, or one holding such a type by value or through an owning reference? A number, a
// bool, a raw pointer or a borrowed reference is not (a cursor or a flag is stored freely).
int shapeStoredShaping(INode *type);

// Called before the loan walk of 'fn': settle what the walk will ask, checking
// the methods of the types it meets that are waiting to be (a demand, outside any
// walk). 0 where something cannot be settled yet and 'maydefer' says the walk
// may wait: the caller then queues it with shapeWalkDefer. 1: walk now, an answer
// still unsettled being taken as yes.
int shapeWalkReady(FnDclNode *fn, int maydefer);

// Ask for the functions 'fn' calls by name to be checked, those never asked for
// (a folded method of a lent body is called without being named), so that what a
// call of them does can be read when the walk of 'fn' asks (reshape.h)
void shapeDemandCallees(FnDclNode *fn);

// Queue the loan walk of 'fn', with its drop walk when 'drops', and its seams'
// rules when 'seams'
void shapeWalkDefer(FnDclNode *fn, int drops, int seams);

// The end of type check: make every queued walk
void shapeWalkDeferred(void);

// How many answers about what a call does were not settled (a body not checked
// yet, taken as yes). A loan walk that meets one withholds its verdict and asks to
// be made again at the end of type check (flowShapeRetry), unless it is that walk
extern uint32_t shapeUnsettled;

// A struct declaring 'ShapeChanging' has been laid out: it is checked against
// what the compiler finds, at the end of type check
void shapeDeclared(StructNode *st);
void shapeDeclaredCheck(void);

// Does the package's include file say this type is shape-changing, though its
// source does not? True of a type of the package the compiler found so
int shapeRecordable(StructNode *st);

// Does the package's include file say this type's methods reshape nothing a caller
// holds a borrow into ('ShapeKeeping', below)? True of a type of the package with
// a method a trait could dispatch to, each of which the compiler found so. The
// file is all an importer has of the methods' bodies, so it takes the type as the
// file says: a value of the type goes behind a '+ ShapeKeeping' reference only if
// the file records it (shapeKeepsVia)
int shapeKeepRecordable(StructNode *st);

// What the include file records of a function it cuts to 'extern' (incfile.c, '@heldwrites'):
// the held walk's findings in its body, as a mask. Bit 0: found whatever the caller hands in;
// bit k+1: found when parameter k is held. 0: nothing found
uint32_t shapeHeldRecord(struct FnDclNode *fn);

// What the include file records of a function it cuts to 'extern' about globals ('@reshapes'):
// shapeReshapeRecord returns the spelled types (itypeSpellCat) of the values a global of the compile
// reaches that the body, or what it runs, reshapes through a global when handed nothing; the keys
// are allocated in *keysp. shapeRecordReshapes asks a bodiless callee's record of a type: the
// importer's side, where the library's own globals are not visible
uint32_t shapeReshapeRecord(struct FnDclNode *fn, char ***keysp);
int shapeRecordReshapes(struct FnDclNode *callee, INode *cont);
// Every '@reshapes' key any include file parsed gives (shapeRecordKeyAdd, from the parser, deduped),
// and whether 'cont' is spelled as one of them (shapeRecordKeyKnown; 0 at once when no include file
// recorded any)
void shapeRecordKeyAdd(const char *key);
int shapeRecordKeyKnown(INode *cont);
// Could a call of 'fn' run a function that records a reshape of 'cont' (a library's private global)
int shapeCallRunsRecord(struct FnDclNode *fn, INode *cont);
// A function stored into a region's hook (a MemRegion's allocFn, resizeFn, releaseFn or sizeFn) that runs
// an include-file function with a record is refused (ErrorRegionHook): the record query reads a call
// through a hook as running nothing recorded, and this is what makes that so
void shapeHookRecordCheck(INode *at, INode *val, const char *hook);
// Is 'name' one of the four hook fields of core's MemRegion
int shapeIsRegionHookName(const char *name);

// '+ ShapeKeeping' on a virtual reference: does a call through '&<Trait' on a value
// of the struct 'impl' reshape nothing the caller may hold a borrow into? It holds
// when no method the trait dispatches to, in its body or in anything it calls,
// reshapes a shape-changing value reached through a shared mutable path: a
// parameter (a '&mut', or a 'mut'/'mut1' owner) or what the value captures or
// holds by reference. Writing fields and elements, the method's own new
// collections, 'uni' and owned parameters, '&' and 'imm' reads are unrestricted. It is
// reshape.c's own question, asked of the types the method reaches (shapeTypeReshapes),
// so the coarse answer is the same: a callback that pushes to a captured list lacks it,
// whichever list the caller borrowed from.
// ShapeKeepsPending: a body is not type checked yet; the caller accepts the value
// and has the check made again at the end of type check (shapeKeepDeferred).
// 'why' (may be NULL) gets the reason on ShapeKeepsNo.
enum { ShapeKeepsYes, ShapeKeepsNo, ShapeKeepsPending };
int shapeKeepsVia(StructNode *impl, StructNode *trait, char *why, size_t size);
void shapeKeepDeferred(void);

// A call that no candidate took, because a value was refused for a virtual reference
// marked '+ ShapeKeeping' (refMarksUnmet), says why in the 1500 form, as a function
// taking the same value does, in place of "no candidate accepts the arguments".
// shapeRefusedClear is called before a call's candidates are tried; refMarksUnmet
// notes the last refusal (shapeRefusedNote); fnCallNoCandidate asks shapeRefusedReport
// to report it at the call, which answers whether it did
void shapeRefusedClear(void);
void shapeRefusedNote(StructNode *impl, StructNode *trait);
int shapeRefusedReport(INode *at);

// A reference to a plain function made a virtual reference marked '+ ShapeKeeping':
// the function is held to the same (reported at 'from')
void shapeKeepFnRef(INode *from, INode *to);

// Does a call of 'call' go through a virtual reference marked '+ ShapeKeeping'?
int shapeKeepingCall(FnCallNode *call);

// ---- Deaths -------------------------------------------------------------------
// A value's death runs code no call node names: its 'final', its enum's, those of
// what it holds, and an owner's release of what it points at. A check of calls
// reaches it only by asking each of these as a written call of it would be asked.

enum ShapeDeathKind {
    DeathFinal,     // 'final' is a 'final', or a method of a region or a lock, handed a '&uni' of 'self'
    DeathVirtual,   // code the type does not show: what an owning virtual reference ('self') frees
    DeathFrame,     // a generator ('self') left at a seam: what its frame holds
    DeathUnsettled  // an arena ('self') dying while the types it may hold are not all known yet (shapeArenaClose)
};

typedef struct {
    FnDclNode *final;   // DeathFinal alone
    INode *self;        // the type whose value it runs on
    uint8_t kind;       // ShapeDeathKind
} ShapeDeath;

typedef int (*ShapeDeathFn)(ShapeDeath *death, void *ctx);

// Call 'fn' on each piece of code the death of a value of 'type' may run, as
// generation emits it (genlFinalizeAt, genlRegionDealias, genlGenDrop), until one
// answers nonzero (returned). A raw pointer and a borrowed reference die with
// nothing run; a collection's elements die in its own 'final' (mem.finalize)
int shapeEachDeath(INode *type, ShapeDeathFn fn, void *ctx);
// An arena ('NoLoanMut' struct) finalizes the values it holds, which enter through a method that
// takes them by value ('alloc[T]'), and no field shows their type. shapeArenaNote records, as a
// method of such a struct is type checked, the types it takes by value; the death of any
// 'NoLoanMut' struct runs the 'final' of each (shapeEachDeath). Until shapeArenaClose says the
// record is complete (the bodies generic instances left have been made) that death is
// DeathUnsettled, which every consumer takes as not yet answerable
void shapeArenaNote(FnDclNode *fn);
void shapeArenaClose(void);
// A package's own compile records the types it allocates into an arena, and a program that imports
// the package never checks those bodies. The package's include file marks each such type whose
// death runs code ('@arenaheld', incfile.c); the importer reads the marks as it parses the file and
// records each type here, before shapeArenaClose; the generator reads the completed record
uint32_t shapeArenaCount(void);
INode *shapeArenaAt(uint32_t i);
void shapeArenaImport(INode *type);
// Does the death of a value of 'type' run any such code?
int shapeDeathRuns(INode *type);
// Does a value of 'type' own an arena (a 'NoLoanMut' struct its death walk goes through), directly or
// through what it holds? Its death then runs the 'final' of types no field shows (shapeArenaNote)
int shapeOwnsArena(INode *type);
// Call 'visit' on each struct the death walk of a value of 'type' goes through (the type itself if
// a struct, what a reference, array, tuple or field holds), once each, whether or not its death
// runs code: the types a library's include file must mark when it allocates a type it cannot spell
// (an 'Rc[mut, T]') into an arena
void shapeEachReached(INode *type, void (*visit)(INode *st, void *ctx), void *ctx);
// The region methods that making or copying a reference of type 'reftype' runs, which are
// no deaths: 'alloc' and 'init' ('copy' zero), or 'aliasRef' ('copy' nonzero)
int shapeEachHook(INode *reftype, int copy, ShapeDeathFn fn, void *ctx);

// Reading a typed body, shared with reshape.c. siVisit calls 'fn' on every node
// of an expression tree, each before what it holds, and stops when 'fn' answers
// nonzero (returned). siVisible: the compiler can read what this function does
// (it has a body here, and is not a trait's). siBodyReady: its body is type
// checked. siNamedVar: the variable a name use names, or NULL.
typedef int (*SiVisitFn)(INode *node, void *ctx);
int siVisit(INode *node, SiVisitFn fn, void *ctx);
VarDclNode *siNamedVar(INode *node);
int siVisible(FnDclNode *fn);
int siBodyReady(FnDclNode *fn);

// Layer 2 of a call's check (reshape.h), read from the body of 'fn'. Does it write
// any field of what its parameter 'k' points at, hand its storage to code that may
// free it, or pass it to a callee that does? Does it reshape a value of the
// collection type 'cont' that is not its own local: through a parameter or a global
// ('viaparams'), or only through something that is no parameter of its own?
// Code the compiler cannot read, or whose body is not checked yet, answers yes.
int shapeParamReshapes(FnDclNode *fn, uint32_t k);
int shapeTypeReshapes(FnDclNode *fn, INode *cont, int viaparams);
// The same through a global alone, for a call made while a borrow into a 'var' global is held:
// a virtual call or a call of a function value in the body (or in what it calls) is taken to
// write any global, whatever it is handed
int shapeTypeWritesGlobal(FnDclNode *fn, INode *cont);
// The same asked only of what the callee's own body cannot see (a global written by name, unseen code);
// a store through its own parameter, or the death of what it held, is not counted
int shapeTypeWritesGlobalByName(FnDclNode *fn, INode *cont);
// An 'extern' function handed an argument whose type can reach something callable (a '&fn', a virtual
// reference, a closure or trait object an owner holds): C may call it back into Cone code that writes
// a global
int shapeExternHandsCallable(FnCallNode *call, FnDclNode *callee);
// Can a value of this type reach anything callable?
int shapeExternReachesCallable(INode *type);
// Call 'add' on each function a release at 'node' (a node of a typed body, or a
// parameter) may run, so that it and what it calls are demanded before it is asked about
void shapeDeathFns(INode *node, void (*add)(FnDclNode *fn, void *ctx), void *ctx);

#endif
