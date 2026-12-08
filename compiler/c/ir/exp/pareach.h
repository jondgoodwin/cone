/** 'parallel each': a loop whose passes run at the same time on the actors' workers
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef pareach_h
#define pareach_h

// 'parallel each x in src { body }' is parsed as 'each' is (parseEach): the same
// block marked FlagEach, with FlagParallel beside it. A number range keeps its
// two bounds in two hidden variables, a first and a last, each initialised
// with one bound (FlagParIncl for '<='), and the block has three statements;
// anything else keeps the source in one, and has two.
//
// Type check builds the loop (parallelEachLower, from blockTypeCheck) once it
// knows what the source is. Only a source the compiler can split into index
// ranges is accepted -- an array, a slice, a type lending an array (a list), a
// number range -- and the loop is built over an index range:
//
//   [ the source, held and lent as a slice, or the range's bounds ]
//   let lo = 0;                 // the range of passes: [lo, hi)
//   let hi = the source's length   (a range: its count, which generation works out)
//   var k = lo;                 // the index a piece counts through
//   loop { if k >= hi {break}; let x = &slice[k]; k++; ...body... }
//
// The statements before 'k' run where the loop is written; 'k' and the loop
// are the PIECE, which generation outlines (genlParallelRun) into a function of
// its own, '(data *u8, lo usize, hi usize)', with 'lo' and 'hi' that piece's.
// The actors package's parallelEach runs it over [0, hi) in pieces; each piece
// finds whatever the loop uses from outside through a record of pointers to
// the variables, which stay where they are in the caller's frame. Variables the
// loop uses from outside are therefore read in place, borrowed for the loop;
// that nothing writes them is checked here (parallelEachCheckBody).
//
// A source that is one of core's cursors (ArrayChunks, ArrayMutChunks, ArrayMutItems
// and the ones their 'indexed()' and an array's give: parCursorOf) is held whole in
// 's'/'sm', the range is [0, s.len()) and the item s.at(k): for a chunk a slice of
// the run, which no other pass reaches. What is lent, '&' or '&mut', is what the
// cursor's own types say. An indexed cursor's 'at' gives the position and the item
// as a tuple, which the loop's two variables unpack ('pair'').
//
// The hidden variables carry names no source can spell, so generation finds
// the parts of the loop by name, whatever statements are hoisted between them.
extern Name *parLoName;     // lo
extern Name *parHiName;     // hi
extern Name *parKName;      // k
extern Name *parFirstName;  // A number range's first bound
extern Name *parLastName;   // and its last
extern Name *parSliceName;  // The slice walked, lent as the source's own slice
extern Name *parBagName;    // A builder's bag of pieces, which the passes do write
extern Name *parSliceMutName; // ... when it lends its items to be changed (mutItems, a '&mut' slice)

// Make the names, once
void parallelEachNames();

// 'xs.parallel().sum()' (and 'fold', 'findFirst') is a call of the actors package's
// function on the view, rewritten in name resolution by its shape (fnCallNameRes);
// '(a ..< b).parallel()', the view of a number range, is a call of the actors
// package's rangeBefore ('..=', rangeThrough); a range in parentheses that no
// 'parallel()' asks for is refused (parallelRangeValue, which answers 1)
int parallelReduceIs(FnCallNode *node);
void parallelReduceNameRes(NameResState *pstate, FnCallNode **nodep);
int parallelViewNotFound(FnCallNode *callnode, INode *objdereftype, Name *methsym);
int parallelRangeIs(FnCallNode *node);
void parallelRangeNameRes(NameResState *pstate, FnCallNode **nodep);
int parallelRangeValue(FnCallNode **nodep);

// The actors package's parallelEach, which the loop is run by, once a parallel
// each has found it
extern FnDclNode *parallelEachFn;

// Which of a range's two hidden bound variables is type checked first (0 or 1):
// the one that is not an untyped literal, so that the other takes its type; and
// the second takes the first's type once the first is checked
uint32_t parallelEachBoundsFirst(BlockNode *outer);
void parallelEachBoundType(BlockNode *outer, uint32_t first);

// Build the loop, once the source (and a range's bounds) have been checked.
// Written directly in an actor's behaviour (not in the body of another parallel
// each) the loop is followed by a statement that cuts the behaviour there, an
// AwaitNode with 'par' set (await.h), so that the behaviour returns to its
// actor's dispatcher while the pieces run, and the rest of it runs after the
// last piece. Written in any other method of an actor, the loop runs where it
// stands, the worker running pieces until it is done
void parallelEachLower(TypeCheckState *pstate, BlockNode *outer);

// A parallel each's body is being checked, or no longer is: a loop inside it
// is a piece of a piece and is not cut (the check is made per function)
void parallelEachEnter(TypeCheckState *pstate);
void parallelEachLeave();

// Check the body's rules that need its types, once its statements are checked:
// nothing declared outside the loop is written or lent for writing
void parallelEachCheckBody(TypeCheckState *pstate, BlockNode *outer);

// Once every body is type checked: a call a body makes of a function (whose body is
// here) that writes a global, itself or through what it calls, is ErrorParWrite
void parallelHelperGlobalsCheckAll(void);

// The stopgap that keeps a 'Gc' out of actors and parallel loops (ErrorGcStopgap):
// a collector that runs whenever a program says. The body's allocations, calls
// and literals of a type holding a reference into a traced region that is not
// actor-local are refused; so is a declaration of one (an actor's state field,
// a method's parameter). A reference into an actor-local region is let by.
// 'where' says which: "an actor", "a 'parallel each' body".
void gcStopgapCheckBody(INode *body, const char *where);

// An allocation in an actor-local region (a call of the actor's 'allocRegion', which
// 'new self[T](...)' is, or 'ActorGc[...]()') from the body of a 'parallel each'
// is refused (ErrorActorGcPiece). This asks it of every such loop in a method of an
// actor, once type check has finished; the loop's own check asks it as it is made
void gcPieceCheckBody(INode *body, const char *where);
void gcStopgapCheckDcl(INode *node, INode *type, const char *where);

#endif
