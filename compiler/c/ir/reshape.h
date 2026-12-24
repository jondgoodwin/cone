/** Could a call change the shape of a collection a borrow points into?
 *
 * A borrow into a shape-changing value (a list, a string, a dictionary: shapeinfer.h)
 * through a shared path is allowed. It is refused only if, while it is alive,
 * something could reshape that value. The same name changing it is the loan
 * walk's own freezing (flowpath.c, pwCall). This is the other half: a change
 * through another name, or a call that might make one. The loan walk asks it of
 * every call made while such a borrow is held or in flight (flowpath.c,
 * pwShapeCall), and reshape.c answers from the types, never from names.
 *
 * A call could reshape a collection of type 'cont' when:
 * - it is a method whose writable 'self' is a 'cont', and the method (in its body,
 *   or what it calls) writes any field of the collection, the header of storage,
 *   runs a finalizer of an element that has one (frees what it owns), or moves
 *   such an element out of the storage and does not put it back (layer 2; layer 1,
 *   for a method whose body is not visible: assumed to). The
 *   receiver's own place is not the shared one when nothing else reaches it: a
 *   local the function owns, or reached through 'uni' references only;
 * - or an argument can reach a value of the type 'cont' (by containment, a field,
 *   an element, a variant, a pointer, a reference, an owner) through a path the
 *   callee may write by, and the callee does not provably leave it alone: its body
 *   is not visible, or it (transitively) reshapes a value of that type that is not
 *   its own local. Where the borrow was taken through a field of a struct, or an element
 *   of a list that holds its elements, 'cont' is that one value: an argument reaches it
 *   by reaching that struct (the owner), or by a reference to a 'cont'; a 'cont' that
 *   another struct holds is another value. A reference that is read-only (`&`, `&imm`) cannot write what
 *   it reaches, and a value this function owns whole is nobody else's; except what is reached past a
 *   shared 'mut' owner ('Rc[mut]') or a writable borrow held within what is handed over ('& &mut'),
 *   which can be copied out of either and written through;
 * - or it is a mutable virtual call, through a '&<mut Trait' receiver (a '&<mut fn' called is
 *   one): the type behind it is hidden, and the trait method's declared 'self: &mut Trait' names
 *   no fields, so the call is asked of the virtual reference it was made through, which could
 *   reach any container (a closure that captured the list, a struct that holds it);
 * - or, handed nothing that reaches the type, it is a callee that reshapes one
 *   through a global;
 * - or the borrow points into a 'var' global, or into anything reached from one (the
 *   loan's 'globalview'), or is reached through a reference a caller lent where a 'mut'
 *   global reaches 'cont' (reshapeMutGlobalsReach; 'globalview' 2): a call whatever it is handed
 *   that is code the compiler cannot read (a virtual call, a function value, a Cone function
 *   without a body here), or that reshapes a value of 'cont' through a global by the same
 *   inference (shapeTypeWritesGlobal, where a virtual call in a body counts as writing any
 *   global), for a function may write a global by its name and no summary is kept of which. The
 *   intrinsics, an init and a call through a virtual reference marked '+ ShapeKeeping' are
 *   exempt, an 'extern' C function is asked of what it is handed; a 'let' global is no such
 *   borrow.
 *
 * 'clear', 'pop' and 'truncate' each write the length; 'set' of a String finalizes
 * the String it replaces, and 'set' of a number runs nothing. Moving elements about
 * within the storage ('swap', a sort) destroys none and moves none out, and what an
 * element owns stays where it is. An assignment or a swap through another name is no
 * call, and is asked the same (reshapeStoreHits, flowpath.c pwShapeStore): 'm[0] = s'
 * finalizes the element it replaces.
 *
 * An owner is asked the same of a borrow into what it owns: a store over an owning reference
 * frees what it points at (reshapeOwnerCont, reshapeIsOwner), so a callee that stores over an owner
 * of the type, or any store that does, is a change of the container.
 *
 * An enum is asked the same of a reference narrowed into one of its variants: the
 * borrow is allowed, and refused only if something could change which variant the
 * value holds while the narrowed reference is used (reshapeIsSum). What reshapes an
 * enum is storing over the whole value, or swapping it, by this name or another, in
 * the function or in a callee. Writing a field within the variant does not.
 *
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef reshape_h
#define reshape_h

// How a value of one type reaches a value of another (reshapeReach's bits)
enum ReshapeReach {
    ReachContained = 1,     // by containment alone: a field, an element, a variant
    ReachBorrowed = 2,      // through some reference, pointer or owner
    ReachVirtual = 4,       // through a virtual reference, which could be anything (not one marked '+ ShapeKeeping': nothing a call through it does reshapes what the caller reaches)
    ReachGaveUp = 8,        // the type graph was too large to follow: taken as reaching
    ReachOwned = 16,        // set beside ReachBorrowed when every reference on the way owns what it points at ('Uni', 'Rc', 'Arc')
    ReachSharedOwner = 32,  // set beside the others when a shared 'mut' owner ('Rc[mut]'), or a writable borrow held within the type asked of, was passed through on the way
    ReachClosure = 64       // set beside ReachVirtual when what is reached is an erased closure not marked '+ ShapeKeeping' or '+ Sendable' (row 1207): code a call runs that may write by a shared 'mut' owner it holds
};

// Can a value of 'type' reach a value of the struct 'cont'? 'writable' asks only
// of what can be written: a read-only reference (`&`, `&imm`) is followed only to what
// it holds that can still be written (writable borrows, shared 'mut' owners).
unsigned reshapeReach(INode *type, INode *cont, int writable);
// A read-only virtual reference that is a call's receiver: reshapeReach asks it as a closure is (row 968)
extern INode *rcRecvRO;
// Is a virtual call's receiver, lent as an owner's own, asked as any argument is (row 968)? On (a mutant sets it to 0 to show the tests need it)
extern int reshapeAskVirtualRecv;

// Does a value of 'type' hand over code that may write by a shared 'mut' owner it holds, which no
// call's body names: an erased closure ('&<fn()', 'Box[fn()]') not marked '+ ShapeKeeping' or '+ Sendable' (whose captures hold no shared 'mut' owner), held
// by reference or by value, or within what is handed over (row 1207, the caller's half of the
// lifetime rule: a call handed such a closure beside a borrow through a shared 'mut' owner)
int reshapeHandsClosure(INode *type);

// '*&x' is 'x': what the expression 'e' names once each dereference of a borrow
// written where it is dereferenced is taken as the place borrowed
INode *reshapeUnborrow(INode *e);

// Is this place one the function owns whole: a local (or a by-value parameter)
// that is no reference, and a field or array element of one? Nothing else can
// reach it, so it is no other name for a value reached through a shared path.
int reshapeUniqueLocal(INode *place);
// The same, asked for a container that may be an owner (reshapeIsOwner): a local holding an
// owning reference is then the owner's own place, which nothing else reaches
int reshapeUniqueLocalOf(INode *place, INode *cont);

// Is this type an enum (or a tagged trait): a value that holds one of several variants?
// A reference narrowed into one of its variants is a borrow into it, and what reshapes
// it is a change of which variant it holds: the whole value stored over, or swapped,
// through another name. Writing a field within the variant is not a reshape.
int reshapeIsSum(INode *type);

// Does storing over the place 'lval' reshape a value of 'cont'? A store of the type
// itself replaces one whole (an enum then may hold another variant; a collection
// frees its block), and so does a store of a value that holds one by value (a struct
// with a list or an enum for a field). A store over an element of a collection, found
// by indexing it, that owns something (a String, an element of a 'List[String]')
// frees what the old one owned: a borrow of its bytes dangles. A number stored, any
// element written that owns nothing, and a field of a struct that merely holds a String
// reshape nothing.
int reshapeStoreHits(INode *lval, INode *cont);

// The container may be an owner instead of a struct: a borrow into what an owning reference
// ('Uni', 'Rc', 'Arc', a region a program declares) points at is a borrow into a value that is
// freed when the owner is stored over, by this name or another, in the function or in a callee.
// The container is then the owner's reference type, one node for all the same types
// (reshapeOwnerCont); a call reshapes it when it is handed a path it may write to a place
// holding one and stores over it, and a store does when it replaces one whole or a value
// holding one by value or through owners alone. Writing the value the owner points at in
// place, or a field of it, reshapes nothing.
int reshapeIsOwner(INode *cont);
INode *reshapeOwnerCont(INode *ownertype);
// Is the owner 'cont' out of reach of the receiver (of type 'recvtype') it is lent as to a
// method: a unique owner ('Uni'), with nothing the receiver holds leading to an owner of its
// type except what the receiver itself owns uniquely? Then every one it reaches is below it
int reshapeOwnerAbove(INode *cont, INode *recvtype);

// A global (a module-level variable, or a static) has been type checked. Whether
// any global can reach a collection type decides whether a call that is handed
// nothing reaching it still needs asking about
void reshapeNoteGlobal(VarDclNode *var);
// A global whose type is established and not yet noted, while what its layout
// queued is checked; and the note of every such one, early
void reshapeGlobalUnderWay(VarDclNode *var);
void reshapeNoteUnderWay(void);
int reshapeGlobalsReach(INode *cont);
// ... and a global of a library, known by an include file's '@reshapes' key, for a question asked of 'fn':
// only if 'fn' runs, or may run, an include-file function that records the key (row 1243)
int reshapeGlobalsReachFor(FnDclNode *fn, INode *cont);
// The containers some global reaches that a call could be asked about (a shape-changing struct, an
// enum, a trait, an owner's type), each once: what an include file records of a function body it
// leaves out is asked of each (shapeReshapeRecord, '@reshapes'). Valid until the next call
uint32_t reshapeGlobalConts(INode ***conts);
int reshapeMutGlobalsReach(INode *cont);
// The globals noted so far, for a check that must name every type one can reach
uint32_t reshapeGlobalCount(void);
VarDclNode *reshapeGlobalAt(uint32_t i);
// Hide the globals after the first 'limit' from the questions above (UINT32_MAX
// hides none), returning the limit that stood. A body made later is checked
// against the globals noted when it would have been (ir/stmt/fnbody.c)
uint32_t reshapeGlobalLimit(uint32_t limit);

// Why a call could reshape
enum ReshapeWhy {
    ReshapeNot,
    ReshapeReceiver,    // a method taking the collection writable, whose body writes a header field
    ReshapeReceiverUnseen,  // the same, a method whose body the compiler cannot see: layer 1 assumes it does
    ReshapeUnseen,      // a callee whose body the compiler cannot see, handed a writable value that can reach it
    ReshapeBody,        // a callee handed a writable value that can reach it, whose body reshapes one
    ReshapeGlobal,      // a callee that reshapes one through a global, handed nothing that reaches it
    ReshapeStore,       // a store through another name (not a call): reshapeStoreHits
    ReshapeGlobalView,  // a callee that may write a 'var' global the borrow points into: code the compiler cannot read, or one that reshapes the type through a global
    ReshapeGlobalMaybe, // the same, the borrow reached through a reference a caller lent that may be a 'var' global (one reaches the type)
    // A release (a death, or a region's hook), whose code no call node names. The callee
    // is the function run, NULL for code the type does not show
    ReshapeDeath,       // it changes a value the dying one reaches, or one through a global
    ReshapeDeathGlobal, // it may write a 'var' global the borrow points into
    ReshapeDeathGlobalMaybe     // the same, the borrow reached through a reference a caller lent
};

typedef struct {
    uint8_t why;            // ReshapeWhy
    FnDclNode *callee;      // the function called, when known
} ReshapeVerdict;

// A call no borrow is asked of: an intrinsic, an init, or one through a virtual
// reference marked '+ ShapeKeeping'
int reshapeCallExempt(FnCallNode *call);

// May this call store over a value of 'cont' through a global: what a borrow into a 'var' global
// asks of every call (reshapeCall's 'globalview'). Unknown code is taken to
int reshapeCallWritesGlobal(FnCallNode *call, INode *cont);
// The same for a call handed a borrow of a global of another module (flowGateGlobalHanded), whose
// body was checked against its own signature: a store through its own parameter, or the death of
// what it held, is not counted; a global written by name, or unseen code, is
int reshapeCallWritesGlobalByName(FnCallNode *call, INode *cont);

// A death of a value of 'type' (a store over it, its scope's end, a temporary's, an owner's
// last count, 'mem.finalize') runs code no call names: each 'final' is asked what a written
// call of it would be asked (shapeEachDeath). reshapeHook asks the same of a region's
// 'alloc' and 'init', or ('copy') its 'aliasRef'. The other parameters are reshapeCall's;
// 'local' says the borrow points into locals ('mine')
int reshapeDeath(INode *type, INode *cont, INode *owner, int local, int globalview, ReshapeVerdict *verdict);
// The same asked of one death alone, so a walk of a value's deaths in the order they run
// (shapeEachDeath) can ask which of them reshapes a collection and which later one reads
// a borrow into it
int reshapeDeathOne(ShapeDeath *death, INode *cont, INode *owner, int local, int globalview, ReshapeVerdict *verdict);
// Does this one death reshape the value's own storage (its own 'final' changing what its 'self'
// holds)? Asked where the borrow into that storage is not marked for the shape check (a local's
// own place, frozen against writes by its name) and so names no container
int reshapeDeathOwn(ShapeDeath *death);
int reshapeHook(INode *reftype, int copy, INode *cont, int globalview, ReshapeVerdict *verdict);
// A loan that carries a direct set (loanShapeDirect: the collection and the structs holding it by value
// between the lent struct and it) is asked of references and pointers at those alone: the caller hands
// the set here just before reshapeCall, reshapeDeath or reshapeHook, which takes it for that one ask.
// reshapeDirectIntern keeps one copy of each set, 'n' types long, so its address is its identity
INode **reshapeDirectIntern(INode **members, int n);
void reshapeDirectPending(INode **set);
// Does the dying value 'self' reach a 'cont' that is not its own storage? A value that dies
// is held by nobody else, so what it holds by value, what it owns uniquely and a collection's
// own block are its own
int reshapeDeathReaches(INode *self, INode *cont, INode *owner, int local);

// What the loan walk knows of one borrow at one call, beyond the types: per argument (the
// first 16; any past them is asked as the types say), and of the borrow itself
#define CallNoteArgs 16
enum CallArgNote {
    ArgApart = 1,       // a borrow of a place that diverges from the borrow's own (a sibling field,
                        // loanShapeDisjointAt): a value this function owns whole, as a unique local is
    ArgUnreached = 2,   // the borrow points only into locals, and neither this argument nor the function
                        // value called carries a loan that reaches one of them: not asked
    ArgHeldAlone = 4,   // the receiver, a reference holding only the exclusive borrow of locals the
                        // borrow does not point into (the temporary 'text <- a, b' borrows 'text'
                        // through): asked as '&mut text' is
    ArgPlaceApart = 8,  // a borrow of a field place held by value whose chain of owners (its root's type,
                        // each struct down to it) is not in the view's by-value closure and does not
                        // contain the view's entry (pwPlaceApart): no value it lends is the viewed one
    ArgHeldOwn = 64,    // a reference nothing but this call's argument holds the loan of, whose referent holds the
                        // container by value (pwOwnHolder): what a callee reshapes through it is below the referent
    ArgUniqueRef = 16  // the argument is a '&uni' reference nothing else reaches, which the view the caller
                        // holds was not taken through (pwUniqueRefArg): the view is not into what it points at
};
typedef struct {
    uint8_t arg[CallNoteArgs];  // CallArgNote bits
    uint8_t calleronly;         // the borrow points only into what a caller lent (loanShapeCallerOnly):
                                // a unique local lent whole counts only for what is not its own storage
    uint8_t sharedpath;         // the borrow's own path passes through a shared 'mut' owner (loanThroughSharedOwner,
                                // row 1205): a closure called as the receiver may write by it, held handle or not
    uint8_t localview;          // the borrow points only into locals and its path passes through no shared 'mut'
                                // owner (row 1701): a read-only erased closure handed beside it holds no route to write it
} CallNotes;

// Could this call reshape a value of the struct 'cont'? 'meth' is the method it
// calls when its first argument is the receiver (else NULL); 'recvunique' says
// the receiver's place is reached by no shared path, so no other name for it
// exists. 'mine' are the 'nmine' locals the borrow being asked of points into: a local
// lent whole to the call is no excuse for them, as it is for any other. Fills 'verdict'
// when it answers yes. 'owner' is the struct holding 'cont' as a field when the borrow was
// taken through that field (NULL otherwise): the borrow is then into that one value, and an
// argument reaches it only by reaching the owner, or by a reference that points at a 'cont'
// (which may be that very one); a 'cont' held as a field of any other struct is another value.
// 'globalview' says the borrow points into a 'var' global, or into anything reached from one: every
// call is then taken to be able to write that global, but for the intrinsics, an init and a call
// through a virtual reference marked '+ ShapeKeeping'.
// 'skiprecv' says the borrow the loan is of is the receiver's own, an owner lent as the 'self' of
// the method called, and the owner is out of the receiver's reach (reshapeOwnerAbove, or held in a
// local's own storage: loanShapeOwnStorage): only the other arguments are then asked.
// 'recvowner' is the struct the call's receiver is a field of, where the receiver is written as a field
// access ('ui.input.clipboard.append(..)': Input), else NULL. A receiver that is a 'cont' held as a field
// of a struct other than the borrow's 'owner' is another value than the one the borrow is into, and is
// not asked: that needs both known.
int reshapeCall(FnCallNode *call, FnDclNode *meth, int recvunique, INode *cont, INode *owner, INode *recvowner,
    int globalview, ReshapeVerdict *verdict, VarDclNode **mine, int nmine, int skiprecv, const CallNotes *notes);
// 'notes' (or NULL): what the loan walk knows of this borrow and these arguments (CallNotes)
// The struct a field access (through borrows and conversions) is a field of, held by value; else NULL (flowpath.c)
INode *pwReceiverFieldOwner(INode *recv, int owning);
// A value of this type owns all it holds by value and holds no reference, pointer (but a shape-changing
// struct's own block), virtual reference or open trait (flowpath.c, pwValueClosure): 1 if so, else 0
int pwIsOwnedValue(INode *type);

#endif
