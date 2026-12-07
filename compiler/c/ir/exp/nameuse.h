/** Name and Member Use Nodes
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef nameuse_h
#define nameuse_h

// Name use node: every appearance of a name, which name resolution points at
// the declaration it names. One tag, NameUseTag, throughout; whether the use is
// a type, a value or a macro is asked of that declaration (nameUseGroup). A
// member name -- a field, method or operator applied to a value -- is the same
// node, held in a call's member slot and bound only when type check selects the
// member against the receiver's type.
//
// A name reached through a namespace -- 'math3d.Point3' -- is parsed as a
// member access and collapsed into one of these by fnCallNameRes, which stamps
// FlagQualified on it. Nothing after that needs to know which namespace it came
// through, only that it was not written bare: a bare method or field name is
// lowered to 'self.name' and a qualified one never is.
typedef struct NameUseNode {
    IExpNodeHdr;
    Name *namesym;          // Pointer to the global name table entry
    INode *dclnode;         // Node that declares this name (NULL until names are resolved)
    LifeUse *lifeuse;       // The lifetimes a type's use names ('Cursor['a]', lifetime.h), or NULL
    // A pattern in the walk the compiler writes for 'yield each src' with no 'else' (parsegen.c),
    // whose source may be a generator that ends with a value (castPatternBind): 0 for any other
    // name, YieldEachDrops in a generator with no 'ends', YieldEachKeeps in one with 'ends'
    uint8_t yieldeach;
} NameUseNode;

#define YieldEachDrops 1
#define YieldEachKeeps 2

NameUseNode *newNameUseNode(Name *name);
NameUseNode *newNameUseFromLex(Name *name, INode *lexnode);

// Create a working variable for a value we intend to reuse later
// The vardcl is appended to a list of nodes, and the nameuse node to it is returned
INode *newNameUseAndDcl(Nodes **nodesp, INode *val, uint16_t scope);

// Create a new nameuse node pointing to an existing dclnode
INode *newNameUseFromDclNode(INode *dclnode, INode *lexnode);

// Clone NameUse
INode *cloneNameUseNode(CloneState *cstate, NameUseNode *node);

// The declaration a name use names, at the end of its chain of names,
// or NULL while it is unresolved
INode *nameUseGetDcl(NameUseNode *name);

// The group a name use belongs to (ExpGroup, TypeGroup or MetaGroup),
// asked of the declaration it names
NodeGroup nameUseGroup(NameUseNode *name);

// Does this node name a declaration with the given tag? No for a node that is
// not a name use, and for a name use bound to nothing yet
int nameUseNames(INode *node, uint16_t dcltag);

// Create a member name, to be applied to a value and bound by type check
NameUseNode *newMemberUseNode(Name *namesym);
void nameUsePrint(NameUseNode *name);
// Handle name resolution for name use references: bind dclnode to the
// declaration the name refers to, in this module or another
void nameUseNameRes(NameResState *pstate, NameUseNode **namep);

// The function whose body is being resolved, so that a name it cannot find, in
// an '&fn' literal lifted to module scope, is told apart from one that is
// simply unknown (nameUseNameRes)
extern FnDclNode *nameUseFn;
// Refuse lifetimes written on a use of anything but a type, once it is bound
void nameUseLifeCheck(NameUseNode *use);
// After a failed compile, say of each name that meant an enum's variant inside
// the enum's braces, over a type of the module, that it did
void nameUseShadowNotes(void);

// Inside a body an importer expands (NameResState.expander), mark what a bound
// name use names DclExpandReached, for a library compile to export
void nameUseMarkExpandReached(NameResState *pstate, NameUseNode *name);

// Point a bare use of a generic base's member, made inside an extension's braces,
// at the member of the base instance the checked function's extension stands on
void nameUseBaseInstanceMember(TypeCheckState *pstate, NameUseNode *name);

// Report a use of a generic type's own member, which only its instances have,
// at the use 'name', and return 1 if 'dcl' is one
int nameUseTemplateMember(NameUseNode *name, INode *dcl);

// Report a bare field or method name 'name' where there is no self to reach it
// through, naming the fixes where the member's name hides a module
void nameUseNoSelf(TypeCheckState *pstate, NameUseNode *name);

// Report a use of a module's own 'init' or 'final' at the use 'name' and return
// 1 if its bound declaration is one, whether named bare in its own module or by
// a path. The program's stitched init and final run each once, so any use
// would run it twice (ErrorLifecycleNamed). A method named 'init' or 'final',
// and a module's other functions, are not
int nameUseLifecycleNamed(NameUseNode *name);

// A checked node standing where a value is used or thrown away (a statement, the value
// '_ =' takes) that was written as a bare name, 'wasName' (asked of it before it was
// checked, since type check may replace the name), and has no value: a function ('f;',
// '(f);'), whose signature is not a value at all (ErrorNoSize, as in 'let c = f;'), or a
// type ('S;', 'i32;', an alias), which is no typed expression (ErrorNotTyped, as in
// 'let c = (S);'). Reports it and returns 1; returns 0 for any other node. What was
// written with brackets, 'g[i64];', makes an instance of a generic and is no bare name. A type written any other way
// ('*S;', '&S;', 'Box[i32];') is reported whatever 'wasName' says.
// A call's callee is not asked: it is a name bound to a function by design.
int nameUseNoValue(INode *node, int wasName);
int nameUseWasName(INode *node);

// Handle type check for variable/function name use references
void nameUseTypeCheck(TypeCheckState *pstate, NameUseNode **name);

// Handle type check for type name use references
void nameUseTypeCheckType(TypeCheckState *pstate, NameUseNode **name);

// Handle flow checking for nameuse
void nameuseFlow(FlowState *fstate, NameUseNode **nodep);
// Handle flow checking for the variable at the root of a borrowed place
void nameuseFlowBorrowed(FlowState *fstate, NameUseNode **nodep);

#endif
