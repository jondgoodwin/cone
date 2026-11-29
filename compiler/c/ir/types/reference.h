/** Handling for reference types
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef reference_h
#define reference_h

// Metadata for normalized reference type
typedef struct {
    LLVMTypeRef llvmtyperef;
    LLVMTypeRef structype;
    LLVMTypeRef ptrstructype;
} RefTypeInfo;

enum ManagedRefFields {
    RegionField,
    PermField,
    ValueField
};

// Reference node: used for reference type, allocation or borrow node
typedef struct {
    ITypeNodeHdr;
    INode *vtexp;     // Value/type expression
    INode *perm;      // Permission
    INode *region;    // Region
    RefTypeInfo *typeinfo; // normalized ref info
    uint16_t scope;   // Lifetime: its band, 0 global, 1 the caller's, 2+ a block
    Name *lifename;   // The lifetime a signature names on it, or NULL (lifetime.h)
    Name *bound;      // A virtual reference's bound, '&<Trait + 'a': what the referenced value's borrows outlive, or NULL (lifetime.h)
    // A virtual reference's markers, '&<Trait + Shareable', 'Uni[fn() + Sendable]':
    // what the value behind it is promised to be, since its type is hidden. A
    // value is made one only if its type is each (refvirtMatchesRef), and one
    // with fewer markers is a reference with more, never the other way
    // (refvirtMatches). RefMark* bits.
    uint8_t marks;
    // A borrow the compiler made for a variable a closure's body names (a
    // BorrowTag node, closure.c): what an escape's message says to list, so the
    // closure copies the variable instead of borrowing it
    uint8_t capture;
    // Written '+R-perm T' (parsePlus). As an allocation that spelling is
    // refused (allocateTypeCheck, ErrorPlusAlloc); as a single or virtual
    // reference type it is refused (refTypeCheck), and as a match pattern's root
    // at parse (castPatternMark, ErrorPatManaged). A managed reference type is
    // written 'R[perm, T]' (fnCallLowerManagedRef), and allocated
    // 'R[perm, T](...)' (typeLitNewAllocate).
    uint16_t plusSpelled;
    // Written '&[]' (parseAmper), the retired spelling of a slice, '&Array[T]':
    // refused where name resolution settles that it is a type (arrayRefNameRes,
    // ErrorSliceSpelling). '&[]x', the borrow of a value as a slice, is not.
    uint16_t bracketSpelled;
    // The permission was written nowhere and is 'imm' because the type referred
    // to declares Immutable (refTypeCheck, refImmutableDefaultPerm): '&str',
    // 'Uni[str]'. The one reference `as` may make from a 'ro' one while 'trust' is
    // not built (castRefPermCheck); a written '&imm str' is not
    uint8_t permImmDefault;
} RefNode;

#define RefMarkSendable 1
#define RefMarkShareable 2
// '+ ShapeKeeping': a call through the reference reshapes nothing the caller holds
// a borrow into (shapeinfer.h, shapeKeepsVia). The one marker that is a fact of
// the methods the reference dispatches to, not of the value's type alone
#define RefMarkShapeKeeping 4

// The marker a name after a '+' in a reference type stands for, a RefMark bit,
// or 0 where it is not Sendable, Shareable or ShapeKeeping
uint8_t refMarkOfName(Name *name);

// A marker as it is written, 'Sendable', 'Shareable' or 'ShapeKeeping' ('mark' is one RefMark bit)
char *refMarkSpell(uint8_t mark);

// The markers written after a type, ' + Sendable + Shareable', appended to 'buf'
void refMarksCat(char *buf, size_t size, uint8_t marks);

// The first marker a virtual reference promises of its hidden value that 'type'
// is not, as a RefMark bit; 0 where it is each. 'trait' is what the reference
// is to ('&<Trait'): ShapeKeeping is asked of the methods it dispatches to
uint8_t refMarksUnmet(uint8_t marks, INode *type, INode *trait);

// Create a new reference type whose info will be filled in afterwards
RefNode *newRefNode(uint16_t tag);

// Set while a signature's 'self' is checked: the one place '&new' is written
extern int refAllowNewPerm;

// Set while the type a 'new' names is checked: an owning reference type there
// is refused in GPU code as the allocation it makes, not as a type
extern int refNewTypeWritten;

// Does this reference type carry the length of its target: a pointer and a
// count, where a reference to a type with a size is a pointer alone? The target
// decides, whatever the region (itypeLenBodyElem).
int refIsFat(RefNode *ref);

// The two rules of the marker 'Immutable' (itypeIsImmutable), kept apart: the
// permission a reference to such a type takes when none is written ('imm', or
// NULL where the type does not declare it), and the refusal of 'mut', 'mut1'
// and a lock permission on it (ErrorImmutableWrite; answers whether refused)
INode *refImmutableDefaultPerm(INode *target);
int refImmutableBan(INode *lexnode, INode *perm, INode *target);

// Is this owning reference's permission the one written when none is written?
// Answers 0 for a borrow, whose permission a message always spells. A
// diagnostic leaves the default out, 'Uni[T]' and 'Rc[T]', and writes any other
// ('Uni[imm, T]', 'Rc[mut, T]'), so that what it prints reads back as the same type.
int refOwnerPermIsDefault(RefNode *ref);

// Allocate normalized reference type info
void *refTypeInfoAlloc();

// Clone reference
INode *cloneRefNode(CloneState *cstate, RefNode *node);

// Create a new reference type whose info is known and analyzeable
RefNode *newRefNodeFull(uint16_t tag, INode *lexnode, INode *region, INode *perm, INode *vtype);

// Set the inferred value type of a reference
void refSetPermVtype(RefNode *refnode, INode *perm, INode *vtype);

// Set type infection flags based on the reference's type parameters
void refAdoptInfections(RefNode *refnode);

// Is this type a read-only borrow, which copies and so is Clone?
int refIsCopyBorrow(INode *type);

// Whether a reference may cross to another thread, as far as the reference
// itself says (refThreadBinds): what it points at is asked separately
typedef enum {
    RefCrosses,         // It may, if what it points at may
    RefCrossesAll,      // It may, whatever it points at: a function's code
    RefBindsBorrow,     // A borrowed reference
    RefBindsTraced,     // A reference into a traced region
    RefBindsPerm,       // An owner that may be aliased, whose permission is not RaceSafe
    RefBindsShared      // An owner that may be aliased, in a region not declaring ThreadSafe
} RefBinds;

RefBinds refThreadBinds(RefNode *ref);

// The share check's two rules for a reference (itypeNotShareable): does a copy
// of it write a count that is not atomic, or a traced reference's root -- an
// aliasable owner of a region not declaring ThreadSafe, or a traced one -- and
// may it write through a path several threads share: a permission that writes,
// may be aliased and is not race-safe ('mut', 'mut1'), which Cone lets write
// through a '&' of the value holding it
int refCountsPlain(RefNode *ref);
int refWritesShared(RefNode *ref);

// Why a borrow does not qualify to cross as one of the whole program's
typedef enum {
    StaticQualifies,    // It does (what it points at is asked separately)
    StaticNotBorrow,    // Not a borrow at all, or a guard: its own rule decides
    StaticBadPerm,      // Its permission is not imm, opaq or uni
    StaticInvariant,    // Its lifetime is an invariant one, an arena's brand
    StaticUnwritten     // It is not written ''static' (StaticWritten only)
} StaticVerdict;

StaticVerdict refStaticCrosses(RefNode *ref, StaticBorrow how);

// Create a new ArrayDerefNode from an ArrayRefNode
RefNode *newArrayDerefNodeFrom(RefNode *refnode);

// Serialize a reference type
void refPrint(RefNode *node);

// Name resolution of a reference node
void refNameRes(NameResState *pstate, RefNode *node);

// Refuse an owning reference's region that is not a struct declaring 'is RegionRef'.
// A slot naming something other than a type is given the error type.
void refRegionCheck(INode **regionp);

// Judge a managed reference type whose permission is a struct: it must be a
// lock permission, and its region one the lock fits (ir/types/permission.c)
void refLockCheck(RefNode *node);

// Refuse 'mut' on an owner of a region declaring 'Move': a single owner is
// never shared (ir/types/permission.c)
void refSoleOwnerPermCheck(RefNode *node);

// Check what a reference, pointer or slice points at: resolved, and laid out
// only where no layout is in flight, since a reference's size is its kind's.
// '*waiting' says whether its layout may be waiting (structTargetWait).
int refTargetTypeCheck(TypeCheckState *pstate, INode **targetp, int *waiting);

// Type check a reference node
void refTypeCheck(TypeCheckState *pstate, RefNode *name);

// Type check a virtual reference node
void refvirtTypeCheck(TypeCheckState *pstate, RefNode *node);

// Compare two reference signatures to see if they are equivalent
int refIsSame(RefNode *node1, RefNode *node2);

// Calculate hash for a structural reference type
size_t refHash(RefNode *node);

// Compare two reference signatures to see if they are equivalent at runtime
int refIsRunSame(RefNode *node1, RefNode *node2);

// Will from region coerce to a to region
TypeCompare regionMatches(INode *to, INode *from, SubtypeConstraint constraint);

// Would a reference held behind a readable reference, seen as 'to' in place of
// its own type 'from', be copied out by a read where its own type moves?
int refHeldMoveSeenAsCopy(INode *to, INode *from);

// Will from reference coerce to a to reference (we know they are not the same)
TypeCompare refMatches(RefNode *to, RefNode *from, SubtypeConstraint constraint);

// Will from reference coerce to a virtual reference (we know they are not the same)
TypeCompare refvirtMatchesRef(RefNode *to, RefNode *from, SubtypeConstraint constraint);

// Will from reference coerce to a virtual reference (we know they are not the same)
TypeCompare refvirtMatches(RefNode *to, RefNode *from, SubtypeConstraint constraint);

// Return a type that is the supertype of both type nodes, or NULL if none found
INode *refFindSuper(INode *type1, INode *type2);

// What a refused meet of two references adds where their types share a base
// trait, or "" for any other pair of types they are
const char *refNoSuperWhy(char *buf, size_t size, INode *type1, INode *type2);

// The type two references differing only in permission meet as, or NULL
INode *refPermJoin(INode *type1, INode *type2);

#endif
