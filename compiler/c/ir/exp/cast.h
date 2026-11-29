/** Handling for cast nodes
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef cast_h
#define cast_h

// Cast to another type
typedef struct CastNode {
    IExpNodeHdr;
    INode *exp;
    INode *typ;
    Nodes *variants;    // Is: the variants of the matched enum a trait pattern names, once checked; else NULL
} CastNode;

struct NameUseNode;

#define FlagConvert 0x8000  // Cast should convert instead of re-cast (default)
// The conversion a bound pattern desugars to shares its type node with the 'is'
// test before it (parseBoundMatch), and that test name resolves the node for both.
#define FlagMatchBind 0x0001  // Cast: binds a matched value; its type node is the 'is' test's
// A value alone as a match pattern ('case 2', 'case K', 'case Circle') is built
// as an 'is' test holding the value where its type would be, because only the
// matched value's type says which it is: a bare name that is a variant of the
// matched value's enum narrows to it, and anything else is compared with '=='
// (castMatchValueTypeCheck, which clears the flag).
#define FlagMatchValue 0x0002  // Is: a value alone as a pattern, not yet decided between 'is' and '=='
// A borrow through a lock-managed reference, '&mut *p', reads through the
// guard this conversion makes of 'p' (borrowLockPlace): a new owner of the
// value, holding the lock its type's permission names (permHeld), taken as it
// is made and given back at its death. Always with FlagConvert.
#define FlagLockAcquire 0x0004  // Cast: takes a lock-managed reference's lock, making its guard
// A bound pattern's conversion that castBindProject has type checked, as the
// variable it initializes was about to; if the pattern named a variant declared
// as a type, it is now the value of a hidden local, not of the variable
#define FlagMatchChecked 0x0008  // Cast: a bound pattern's conversion, already type checked
// A reference narrowed from an enum to one of its variants, through a borrowed
// reference that other references may share: the collection rule applies to the
// narrowed reference (castSumInterior). Set once the conversion is a plain recast.
#define FlagVariantNarrow 0x0010  // Cast: narrows a shared reference into one of an enum's variants
// With FlagVariantNarrow: what is narrowed is a borrow the 'match' or bound 'if' made itself
// of a place reached as 'uni' ('match &s'), which no other name reaches unless a 'mut' borrow
// of the place is held. Only then is the narrowed reference followed (flowpath.c, pwNarrowAliased).
#define FlagNarrowOwnBorrow 0x0100  // Cast: narrows the match's own borrow of a place reached as 'uni'
// A test that type check narrowed a local or parameter's own name by. No node converts
// anything there, so this tells the loan walk where the narrowing is made (flowpath.c,
// pwNarrowName)
#define FlagNarrowTest 0x0200     // Is: the name tested is narrowed by it
#define FlagNarrowKeeps 0x0400    // Is, with FlagNarrowTest: what is known past it, on some path, rests on earlier tests too
#define FlagNarrowArmAlone 0x0800 // Is, with FlagNarrowTest: where it holds, what is known rests on it alone
// The name is a reference other references may share, read once narrowed through a copy of
// it (FlagNarrowCopy), so the test alone is no reason to walk the function for shapes
#define FlagNarrowShared 0x1000   // Is, with FlagNarrowTest: the name is a shared reference
// The copy flow typing makes of a shared reference it narrowed (castNarrowRef): the
// '-narrow' local's value, or one condition's own
#define FlagNarrowCopy 0x2000     // Cast: reads what the narrowed name points at now
// The binding a guard makes of a variable the arm binds again ('case let T(x) if g'):
// it reads the matched place before the arm is chosen, so it takes nothing from it --
// a payload that moves is viewed through a borrow (castGuardBorrow)
#define FlagMatchGuardBind 0x0020  // Cast: a bound pattern's conversion made for its guard
#define FlagWrittenAs 0x0040  // Cast: written 'x as T' in the source, not a coercion's re-cast (--report-trust tells them apart)
// A trait pattern on an enum, 'case let Measured(m)' [topic 7], binds a virtual reference to the
// trait built from whichever variant the reference points at, chosen by the tag. Only the variants
// that comply have a vtable, so generation tolerates the others: they cannot reach the arm.
#define FlagTraitBind 0x0080  // Cast: a trait pattern's conversion, to a virtual reference over the matched enum

// Create node for recasting to a new type without conversion
CastNode *newRecastNode(INode *exp, INode *type);

// Create node for converting exp to a new type
CastNode *newConvCastNode(INode *exp, INode *type);

// Clone cast
INode *cloneCastNode(CloneState *cstate, CastNode *node);

// Create a new cast node
CastNode *newIsNode(INode *exp, INode *type);

// Which of an enum's variants (by position in 'derived') does this 'is' test name? One
// for a variant, those that comply for a trait pattern. Marks 'has[k]' for each and
// returns how many; 0 where the test names none of them.
uint32_t castIsVariants(CastNode *isnode, StructNode *enumdcl, uint8_t *has);

// A reference narrowed to a reference to a variant of its enum, for flow typing (narrow.h)
CastNode *castNarrowRef(INode *exp, RefNode *to);

// The name at the root of a pattern's type: 'Circle' in 'Circle', '&Circle',
// 'Some[i32]' or '&Some[i32]', or NULL for any other shape, a path among them.
// 'hasargs' (may be NULL) is set when the name was written with type arguments.
struct NameUseNode *castPatternName(INode *typ, int *hasargs);

// Mark a pattern's bare root name, for the parser: it is looked up in the
// matched value's enum before it is looked up lexically (FlagPattern)
void castPatternMark(INode *typ);

// Is this pattern's root name still waiting for castPatternBind? Its type
// cannot be asked of it until it is bound.
int castPatternPending(INode *typ);

void castPrint(CastNode *node);

// A variable initialized by a bound pattern's conversion, about to be type
// checked: if the pattern names a variant declared as a type, the variable gets
// that variant's contents and not the variant. The conversion moves to a hidden
// local declared just before the variable (the matched value under the
// variant's name), and the variable's initializer reads the contents out of it:
// a field of the local, or a borrow of the field where the conversion narrowed
// a reference. Returns 1 when the pattern was one.
int castBindProject(TypeCheckState *pstate, VarDclNode *var);

// Is this cast a reference narrowed from an enum to one of its variants, through a
// reference that other references may share (a 'mut' or 'ro' reference of
// unseen origin), so that a change of variant could come through another name
// while the narrowed reference is used? Such a narrowing is allowed, and the loan
// walk follows it as it does a borrow into a collection (flowpath.c, pwNarrowShared).
static inline int castSumNarrows(INode *cast) {
    return cast->tag == CastTag && (cast->flags & FlagVariantNarrow) != 0;
}

// The enum a cast narrows a reference to into one of its variants, whatever the
// reference's permission, else NULL
INode *castNarrowedSum(INode *cast);

// Name resolution of cast node
void castNameRes(NameResState *pstate, CastNode *node);

// Type check cast node:
// - reinterpret cast types must be same size
// - a bound pattern's conversion narrows a reference, or a value of a sum type
void castTypeCheck(TypeCheckState *pstate, CastNode *node);

// Analyze type comparison (is) node
void castIsTypeCheck(TypeCheckState *pstate, CastNode *node);

// Create the test for a value alone as a match pattern (FlagMatchValue)
CastNode *newMatchValueNode(INode *matchee, INode *value);

// Type check a value alone as a match pattern: the 'is' test of a variant of the
// matched value's enum named bare, or else replaced by 'matched == value'
void castMatchValueTypeCheck(TypeCheckState *pstate, INode **nodep);

#endif
