/** Handling for assignment nodes
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef assign_h
#define assign_h

// Variations on assignment
enum AssignType {
    NormalAssign,
    LeftAssign
};

// Assignment node
typedef struct AssignNode {
    IExpNodeHdr;
    INode *lval;
    INode *rval;
    int16_t assignType;
} AssignNode;

AssignNode *newAssignNode(int16_t assigntype, INode *lval, INode *rval);

// Clone assign
INode *cloneAssignNode(CloneState *cstate, AssignNode *node);

void assignPrint(AssignNode *node);

// Name resolution for assignment node
void assignNameRes(NameResState *pstate, AssignNode *node);

// Is this one tuple-typed lval given a value tuple, which it receives whole?
// (One target of any other type given a list of values is refused.)
int assignOneTakesTuple(AssignNode *node);

// Is this target '_', which takes a value and drops it at the end of the statement?
int assignIsAnon(INode *node);

// Type check for assignment node
void assignTypeCheck(TypeCheckState *pstate, AssignNode *node);

// Perform data flow analysis on assignment node
void assignFlow(FlowState *fstate, AssignNode **node);

// Refuse storing a borrowed reference of type 'rtype' into an lval living at
// 'lvalscope' that would outlive it (assignment, and each direction of a swap)
void assignBorrowLifetimeCheck(INode *lval, uint16_t lvalscope, INode *rtype);

// Refuse a plain store into a place holding an atomic value unless every
// reference on the way to it is 'uni' (assignment, and each side of a swap).
// Answers 0 where refused.
int assignAtomicStoreCheck(INode *lval);

// Note a whole-value store into a plain 'var' global outside the module's
// 'init' (assignment, and each side of a swap), for globalShareCheckAll to
// refuse (ErrorGlobalShare) where the global's declaration is accepted.
void assignGlobalStoreNote(TypeCheckState *pstate, INode *lval);

#endif
