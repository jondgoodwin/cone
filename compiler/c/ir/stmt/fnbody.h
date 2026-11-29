/** A generic type instance's method bodies, made on demand
 *
 * An instance's method is cloned with its signature and 'where' only. Its body is cloned, checked
 * and generated when something refers to it ('--allmethods' makes every body, as the instance is
 * made). Until then 'value' still points at the template's body, so that "has a body" ('value'
 * not NULL, which says a trait's default or a method an object defines) stays apart from "body
 * made" ('later' NULL). Nothing may read the body of a method that is not made: whatever wants one
 * makes it (fnBodyDemand), and never answers from whether it happens to exist.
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

// Set by '--allmethods': every method of every instance is made with the instance
extern int fnBodyAll;

// Above 0 while a data flow walk is under way. No body is checked then: its own
// flow walk would run inside this one, whose state is the one function's. What
// wants a body makes it before walking (fnDclBodyCheck, shapeWalkReady,
// shapeDemandCallees)
extern int fnBodyFlowing;

// Does this declaration have a body that is not yet made?
#define fnBodyUnmade(node) ((node)->tag == FnDclTag && ((FnDclNode*)(node))->later != NULL)

// May this method of a generic type's template wait, in an instance, for a use?
int fnBodyMayWait(StructNode *template, FnDclNode *oldfn);

// Capture what the instance being cloned will need to clone a body later.
// Called once every member of the instance is mapped (cloneStructNode)
FnBodyContext *fnBodyContextNew(CloneState *cstate);

// Copy a method's signature and 'where' only, leaving its body for a use
void fnBodyCloneLater(CloneState *cstate, FnBodyContext *context, FnDclNode *newnode, FnDclNode *oldfn);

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
