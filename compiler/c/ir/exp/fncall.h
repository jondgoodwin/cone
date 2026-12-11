/** Handling for expression nodes that might do copy/move
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef fncall_h
#define fncall_h

// Function or method call node. Also used for array indexing and field access.
// The parsed contents is lowered during type checking, potentially turning
// it into an ArrIndexTag or FldAccessTag node
typedef struct FnCallNode {
    IExpNodeHdr;
    INode *objfn;          // Object (for method calls) or function to call
    INode *methfld;        // Member after '.' or the operator's name: a member NameUseNode, a ULitNode tuple index, or NULL
    Nodes *args;           // List of function call arguments (or NULL)
} FnCallNode;

FnCallNode *newFnCallNode(INode *objfn, int nnodes);
// Create new fncall node, prefilling method, self, and creating room for nnodes args
FnCallNode *newFnCallOpname(INode *obj, Name *opname, int nnodes);
FnCallNode *newFnCallOp(INode *obj, char *op, int nnodes);
// The '...Lower' forms position the new node on an existing one rather than on
// wherever the lexer has reached, which is what a node synthesized after its
// construct was parsed needs.
FnCallNode *newFnCallOpnameLower(INode *oldnode, INode *obj, Name *opname, int nnodes);
FnCallNode *newFnCallLower(INode *oldnode, INode *obj, int nnodes);

// Clone fncall
INode *cloneFnCallNode(CloneState *cstate, FnCallNode *node);

// Does this call give type arguments rather than values?
int fnCallHasTypeArgs(FnCallNode *node);

// Is this a call of a type, a construction written with the type's name and
// parentheses, 'Point(1, 2)', 'List[i32](100)'? Not a variant's, which is its
// own. Name resolution marks it FlagNew; type check asks again of a callee only
// a generic's substitution makes a type, 'T(1)'.
int fnCallIsTypeCall(FnCallNode *node);

// Mark a call of a type (fnCallIsTypeCall) as the construction it is, standing
// at the type's name, where 'new' stood
void fnCallMarkConstruction(FnCallNode *node);

void fnCallPrint(FnCallNode *node);

// Name resolution on 'fncall'
// - If node is indexing on a type, retag node as a typelit
// Note: this never name resolves .methfld, which is handled in type checking
void fnCallNameRes(NameResState *pstate, FnCallNode **nodep);

// Type check on fncall. 'expectType' is the type the call's value is wanted as,
// or unknownType: a generic whose type arguments its own arguments leave unsaid
// takes them from it (genericSubstitute).
void fnCallTypeCheck(TypeCheckState *pstate, FnCallNode **node, INode *expectType);

// A name that is an empty variant, 'Lamp.Red' or 'None', met by name resolution
// where a value is wanted (FlagValueTermName, set by the parser): replaced by
// that variant's construction, the literal it was once written as, 'Lamp.Red[]'.
// Done there, not at type check, so that everything which asks of a statement
// whether it gives a value finds a call. Likewise the instance's name with its
// type arguments, 'None[i32]' (FlagValueTermCall).
void fnCallVariantTermNameRes(NameResState *pstate, INode **nodep);

// The enum's name ('Option' or 'Result') of a construction of a variant that
// leaves a type parameter unnamed by its values and writes no type arguments,
// 'None', 'Ok(v)', 'Err(e)'; NULL for anything else
Name *fnCallOpenVariantFamily(INode *node);

// The indexes of a place written to, marked while the place is checked: on a type
// declaring '&[]', each is lowered as '&mut x[i]' would be. 'fnCallSetPlace'
// marks every index of the chain of field reads and indexes that leads from
// 'place' to its root ('a[g].b[i].n' of 'a[g].b[i].n = 5' has two) and answers
// what 'fnCallSetPlaceEnd' takes to unmark them, in the order marked.
uint32_t fnCallSetPlace(INode *place);
void fnCallSetPlaceEnd(uint32_t mark);

// A row of a type declaring SoaLayout (a 'SoaList'): 'ps[i].f' is 'ps.f[i]', 'ps[i]' read
// whole is 'ps.rowAt(i)' and 'ps[i] = r' is 'ps.setRowAt(i, r)' (fncall.c, fnCallSoaField).
// 'fnCallSoaRowAssign' lowers the assignment, answering whether it did; 'fnCallSoaRowBorrow',
// asked of a borrow's place, refuses a borrow of the whole row (ErrorSoaRowBorrow), answering
// whether it was one.
int fnCallSoaFieldLower(INode **placep);
int fnCallSoaRowAssign(TypeCheckState *pstate, AssignNode **nodep);
int fnCallSoaRowBorrow(INode *place);

// The index a place written to is, 'x[i]' of 'x[i] = v' (the place itself, not a
// link of its chain); or NULL
FnCallNode *fnCallSetIndexRoot(INode *lval);

// Does this type-checked expression call a function declared to return 'Never'?
int fnCallIsNever(INode *node);

// Find the one field or method that accepts the call's receiver and arguments,
// then lower the node to a function call (objfn+args) or field access (objfn+methfld).
// A receiver held through a reference or pointer is dereferenced where the selected
// method declared 'self' by value; nothing is borrowed on the receiver's behalf, and
// an operator written on a pointer does not reach through at all.
// Returns 1 when lowered, 0 when the receiver's type supports no methods at all
// (so the caller may try another way), and -1 when a diagnostic was reported.
// 'pstate' says whose code the call is written in, for a private member; a
// lowering with none to give passes NULL, which grants only what 'self' reaches.
int fnCallLowerMethod(TypeCheckState *pstate, FnCallNode *callnode);

// The body 'Array[T]' of element type 'elem', the struct whose methods an array
// and a slice call (NULL if it could not be made), positioned on 'errnode'
INode *fnCallArrayBody(TypeCheckState *pstate, INode *errnode, INode *elem);

// The access reaching field 'fld' on 'obj', positioned on 'lexnode': for a
// declared field one field access, for a folded copy an access per hop and
// then one for the copy -- the nesting the hand-written path would produce.
INode *fnCallFieldAccess(INode *obj, FieldDclNode *fld, INode *lexnode);

// We have a reference or pointer, and a method to find (comparison or arithmetic)
// If found, lower the node to a function call (objfn+args)
// Otherwise try again against the type it points to
int fnCallLowerPtrMethod(FnCallNode *callnode, INsTypeNode *methtype);

// objfn names an overload set. Select the one candidate that accepts the call's
// arguments, rewrite the call to that concrete function, then finalize its arguments.
// Answers 1 when that is done, or reported. Answers 0 when the one selected is a
// generic, now instantiated and the call's callee: the call is then an ordinary
// call of an instance, which the caller carries on checking.
int fnCallLowerOverloadFn(TypeCheckState *pstate, FnCallNode **nodep);

// The permission of the borrow a '<-' list takes of its receiver, once, for all
// its entries: what the strongest 'self' among the type's '<-' methods needs,
// and no more than the receiver may give (contentsLowerEntries).
PermNode *fnCallAppendBorrowPerm(INode *lval, INode *colltype);

// A properly lowered call -- objfn names a function, args are all given --
// gets its returned type and its arguments coerced to the parameters. The type
// check state is NULL where the call is injected by a coercion, which has none.
void fnCallFinalizeArgs(TypeCheckState *pstate, FnCallNode *node);

// A closure literal wanted where 'trait' is, which has not exactly one method for
// it to fill: refused, naming what the trait has
void fnCallClosureTraitRefused(INode *lit, StructNode *trait);

// Analyze each candidate a member name binds that is not analyzed yet, under its
// own type's walk state, so that its signature can be compared
void fnCallDemandCandidates(INode *binding);

// The same, for each function candidate's signature alone, not its body
void fnCallDemandSignatures(INode *binding);

// A permission given in the brackets of anything but a region, 'Plain[mut, T]':
// reported, and the node becomes the error it is. 1 if it was refused.
int fnCallRefusePermArg(FnCallNode **nodep);

// The field a struct literal's argument gives a value to: a named value by its
// name, a value by position when no named value comes before it; else NULL
FieldDclNode *fnCallTypeLitField(StructNode *strnode, Nodes *args, uint32_t argi);

// The type the argument at 'argi' (of 'nargs' written) is wanted as when every
// candidate of 'set' that could take that many arguments declares the same type
// for it, else NULL. 'firstparm' is how many parameters the call's receiver fills
INode *fnCallArgAgreed(INode *set, uint32_t firstparm, uint32_t argi, uint32_t nargs);

// Do data flow analysis for fncall node (only real function calls)
void fnCallFlow(FlowState *fstate, FnCallNode **nodep);

// Perform data flow analysis on array index node
void fnCallArrIndexFlow(FlowState *fstate, FnCallNode **node);

// Perform data flow analysis on field access node
void fnCallFldAccessFlow(FlowState *fstate, FnCallNode **node);

#endif
