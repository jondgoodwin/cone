/** Handling for borrow expression nodes
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef borrow_h
#define borrow_h

// Uses RefNode defined in reference.h

// Create a borrowed ref node
INode *newBorrowMutRef(INode *node, INode* type, INode *perm);

// Refuse (reporting it) an owner in a place reached through a read-only borrow
// lent as one that may write
int borrowOwnerLendRefused(INode *owner, INode *perm);

// Inject a borrow mutable node on some node (expected to be an lval)
void borrowMutRef(INode **node, INode* type, INode *perm);

// Rewrite the receiver of a compound assignment that is a reference which moves
// (a sole owner, a '&uni') to the borrow '&mut *x', so that it is not moved
void borrowOpAssgnReferent(INode **from);

// Inject a typed borrow of the temporary at 'node' ('make().get()', for a
// method taking 'self: &'), with the lifetime 'scope' (borrowTempScope): it is
// reached through nothing else, so any permission may be asked
void borrowTempRef(INode **node, INode *type, INode *perm, uint16_t scope);

// Auto-inject a borrow note in front of 'from', to create totypedcl type
void borrowAuto(INode **from, INode *totypedcl);

// Can we safely auto-borrow to match expected type?
// Note: totype has already done GetTypeDcl
int borrowAutoMatches(INode *from, RefNode *totype);

// Is a borrow's operand a literal kept in a constant global: a string literal,
// an array literal of constants, or a named constant holding either?
int borrowIsConstLit(INode *node);

// The slot of the temporary a type-checked place is rooted in, or NULL: the
// value made here -- a call's result, a literal -- that the place is part of,
// or whose owning reference it is reached through ('make().x', '*makeOwner()',
// or 'makeOwner()' itself). A place reached through a borrowed reference or a
// pointer, or rooted in a variable or a constant, has none.
INode **borrowTempRoot(INode **nodep);

// The lifetime, as a scope number, of a borrow of a temporary, or of a place
// rooted in one: no longer than the block it is made in, since it dies at the
// end of its statement, or, extended, of that block
uint16_t borrowTempScope(TypeCheckState *pstate);

// Does a place lend '&uni' (a 'var' local, or a part of one held by value)? See borrow.c
int borrowLocalLendsUni(INode *lval, INode *lvalperm, uint16_t scope, INode *refperm);

// Retype a borrowed constant array literal to the reference type it is wanted as
int borrowConstLitCoerce(INode *from, INode *totypedcl);

// Is 'from' a '&uni' reference (or slice) in a place, wanted as a borrowed reference of its kind?
int borrowUniReborrows(INode *from, INode *totypedcl);

// Borrow from such a '&uni' reference by rewriting it to the reborrow '&mut *from'
void borrowUniReborrow(INode **from, INode *totypedcl);

// The same where the borrowed reference wanted is of another kind or a supertype
// (a virtual reference, a slice of a '&uni' array): the conversion borrows too
int borrowUniReborrowsAcross(INode *from, INode *totypedcl);

// Borrow from such a '&uni' reference as the converted reference's permission wants,
// keeping the type it refers to, for the conversion to be made on the borrow
void borrowUniReborrowAcross(INode **from, INode *totypedcl);

// A compiler-made holder of a '&uni' that may not be borrowed from as one takes
// '&mut' or '&' of it, as the path allows
void borrowUniHeldLook(INode **from);

// The receiver borrow of an '&imm x[i]' being checked, which says the collection must be 'imm' if refused
extern RefNode *borrowImmIndexRecv;

// Is 'from' a '&uni' held where others reach it, so 'perm' cannot be had from it?
int borrowUniSharedPlace(INode *from, INode *perm);

// Refuse, with ErrorBadPerm, asking 'perm' of such a '&uni' where no reborrow is made
int borrowUniSharedRefused(INode *from, INode *perm);

// Refuse, with ErrorBadPerm, a '&uni' held in a place reached through a borrow that only
// reads, where 'perm' (a pattern's or conversion's) may write
int borrowUniReadPathRefused(INode *from, INode *perm);

// Is 'from' a sole owning reference in a place, wanted as a '&uni' borrowed reference?
int borrowOwnerLendsUni(INode *from, INode *totypedcl);

// Lend such an owning reference by rewriting it to the borrow '&uni *from'
void borrowOwnerLend(INode **from, INode *totypedcl);

void borrowPrint(RefNode *node);

// Type check borrow node
void borrowTypeCheck(TypeCheckState *pstate, RefNode **node);

// A plain value given where a call's parameter is a read-only borrow, '&T', of
// exactly its type is lent by the compiler, as '&value' written is. Lending
// ranks below every other match: a candidate counts it only while selection is
// asked for it (borrowLendSelecting), once no candidate takes the call as
// written. A call to one function needs no selection (borrowLendArg).

// Can this argument be lent to this parameter type?
int borrowLendMatches(INode *arg, INode *parmtype);

// Count lending in selection (on), or not (off)
void borrowLendSelecting(int on);

// Does selection count lending this argument now?
int borrowLendOffered(INode *arg, INode *parmtype);

// Coerce a call's argument to its parameter's type, lending it where nothing
// else takes it as it is (else iexpCoerceIn). Answers whether it was met.
int borrowLendArg(TypeCheckState *pstate, INode **argp, INode *parmtype);

// Perform data flow analysis on addr node
void borrowFlow(FlowState *fstate, RefNode **nodep);

#endif
