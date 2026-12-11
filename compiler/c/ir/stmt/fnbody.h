/** Method bodies made on demand: a generic type instance's, and trait default copies'
 *
 * An instance's method is cloned with its signature and 'where' only, and so is a trait's default
 * taken into a type (fnBodyCopyDefault, except where an importer could call the copy). The body is
 * cloned, checked and generated when something refers to it ('--allmethods' makes every body, as
 * the method is copied). Until then 'value' still points at the body it will be copied from, so that
 * "has a body" ('value' not NULL, which says a trait's default or a method an object defines) stays
 * apart from "body made" ('later' NULL). Nothing may read the body of a method that is not made:
 * whatever wants one makes it (fnBodyDemand), and never answers from whether it happens to exist.
 *
 * See compiler/c/doc/nodes/generic.md, "Method bodies on demand".
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef fnbody_h
#define fnbody_h

// What a clone of an instance's bodies needs, shared by its methods
typedef struct FnBodyContext FnBodyContext;

// Set by '--allmethods': every method of every instance, and every default copy, is
// made as it is copied
extern int fnBodyAll;

// A library compile's root module, else NULL. What it exports an importer calls,
// naming nothing here, so the default copies in its own types are made as copied
extern ModuleNode *fnBodyExportRoot;

// Above 0 while a data flow walk is under way. No body is checked then: its own
// flow walk would run inside this one, whose state is the one function's. What
// wants a body makes it before walking (fnDclBodyCheck, shapeWalkReady,
// shapeDemandCallees)
extern int fnBodyFlowing;

// Does this declaration have a body that is not yet made?
#define fnBodyUnmade(node) ((node)->tag == FnDclTag && ((FnDclNode*)(node))->later != NULL)

// Set where an option asks for what every body says (a trust report, optional warnings):
// imported actors' methods are then checked as they are reached
extern int fnBodyImportedEager;

// An imported actor's method: the include file holds it whole, this compile never
// generates it, and its package checked it. Its body is left unchecked, to be checked
// only if an analysis reads it (fnBodyDemand, siBodyReady). Answers 0 where the body
// is to be checked now. 'sigfailed' as for fnBodyNoteCheckable
int fnBodyDeferImported(FnDclNode *fn, int sigfailed);

// Is this such a method, still unchecked?
int fnBodyImportedUnchecked(FnDclNode *fn);

// May this method of a generic type's template wait, in an instance, for a use?
int fnBodyMayWait(StructNode *template, FnDclNode *oldfn);

// A generic method of an instance (or a trait's generic default copied into a type) is
// copied as a shell, with no signature: its type parameters are shared with the template's, and
// its 'value' and 'where' still point at the template's ('where' only says it has one). Its
// signature (vtype, where) is cloned under the instance's substitution when something first
// needs it (fnSigFill); until then 'vtype' is NULL. Whatever reads the signature of a method
// it did not just copy, or of a candidate of an overload name, calls fnSigDemand first.
void fnSigFill(FnDclNode *fn);
// The method whose signature 'fn' has, or will when filled: itself, or the template's it is copied
// from. For what no type argument changes (the permission a receiver is taken with); not a way to
// read a type, which is always the filled signature's
FnDclNode *fnSigPeek(FnDclNode *fn);
#define fnSigDemand(fn) do { if ((fn)->sigdeferred) fnSigFill(fn); } while (0)

// Capture what a clone will need to make a body later: the declarations mapped from
// 'mapfrom' on. An instance's is every member of it, once all are (cloneStructNode)
FnBodyContext *fnBodyContextNew(CloneState *cstate, uint32_t mapfrom);

// Copy a method's signature and 'where' only, leaving its body for a use
void fnBodyCloneLater(CloneState *cstate, FnBodyContext *context, FnDclNode *newnode, FnDclNode *oldfn);

// The copy 'node' takes of 'source', a trait's default (an enum's method, for its
// variants): its body waits for a use where it may. '*context' is NULL before the
// first copy that waits under 'cstate', and shared by the rest; 'mapfrom' is where
// the declaration map stood when 'node' began taking the trait in
FnDclNode *fnBodyCopyDefault(CloneState *cstate, FnBodyContext **context, uint32_t mapfrom,
    StructNode *node, FnDclNode *source);

// The body to copy another declaration's from, for 'fn' whose body is not made
INode *fnBodySource(FnDclNode *fn);

// Note that type check has reached where this body would be checked: it is checked
// when made. 'sigfailed' says the signature was refused, which skips its flow analysis
void fnBodyNoteCheckable(FnDclNode *fn, int sigfailed);

// Clone the body, without checking it (a copy is about to be made from it)
void fnBodyMake(FnDclNode *fn);

// Make the body and check it now, as a call's demand of it once did
void fnBodyDemand(FnDclNode *fn);

// Something refers to this method, or to each candidate of this overload name:
// its body is made before the whole-program checks
void fnBodyQueue(INode *binding);

// An analysis about to read what a function does makes its body now, and every
// body it names, transitively: what it answers never rests on which were made
void fnBodyDemandReach(FnDclNode *fn);

// fnBodyDemandReach for a method, or each candidate of an overload name
void fnBodyDemandReachAll(INode *binding);

// A type declaring GcTraceElements: where it holds a traced reference, generation
// calls its 'gcTraceElements' and that cursor's 'next' by name
void fnBodyTraced(StructNode *type);

// A checked expression or function body to be walked for the references it makes
void fnBodyRoot(INode *node);

// Make every body something made refers to, until nothing more is referred to
void fnBodyDrain(void);

// Is there anything fnBodyDrain has still to do?
int fnBodyPending(void);

#endif
