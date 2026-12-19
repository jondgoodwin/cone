/** Handling for function/method declaration nodes
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef fndcl_h
#define fndcl_h

// What an instance method whose body is not yet made needs to make it (fnbody.h)
typedef struct FnBodyLater FnBodyLater;

// Function/method declaration node
typedef struct FnDclNode {
    IExpNodeHdr;                // 'vtype': type of this name's value
    Name *namesym;
    Name *overloadsym;            // Overload name this declaration also joins (NULL if none)
    INode *value;                 // Block or intrinsic code nodes (NULL if no code)
    LLVMValueRef llvmvar;         // LLVM's handle for a declared variable (for generation)
    DclInfo dclinfo;              // Owner and the facts that decide the linker symbol (name.c spells it)
    GenericInfo *genericinfo;     // Link to generic parms, etc (or NULL if not generic)
    Nodes *where;                 // Its constraints, conditions all required (generic.h), or NULL
    uint16_t vtblidx;             // Method ptr's index in the type's vtable
    // A compute entry point's workgroup size, '@compute(x, y, z)', each 1 when
    // not written; all 0 for any other function (fnDclIsCompute)
    uint16_t compute[3];
    // '@target("sha,sse4.1")': the CPU features the function may use, as LLVM's
    // target-features string ("+sha,+sse4.1"), or NULL
    char *target;
    Name **encnames;              // An '&fn' literal lifted to module scope: the names the function around it had declared by then (NULL elsewhere); nameUseNameRes says so of a name it cannot find
    uint32_t encnamecnt;
    struct ClosureInfo *closure;  // The '()' of a closure literal's hidden struct: what its body captured (closure.h), else NULL
    INode *generatedFor;          // The type a function the compiler generated is part of (structSeesPrivate), else NULL
    struct GenName *gen;          // Written in a '#each #f in #fields(T)' in a generic struct's braces, under a name made of the described field's (meta/fields.h): the instance has one of this per field of T. NULL on any other function
    FnBodyLater *later;           // A generic type instance's method whose body is not made: 'value' is still the template's, which nothing may read (fnbody.h). NULL once made, and on every other function
    INode *instgeneric;           // A generic function's instance: the generic it was made from, else NULL (row 1409)
    Nodes *instargs;              // A generic function's instance: the type arguments it was made at
    uint8_t sigdeferred;          // A generic method of an instance whose signature is not copied yet: 'vtype' is NULL until fnSigFill (fnbody.h). 0 on every other function
    uint32_t reachmark;           // fnBodyDemandReach's traversal that last reached this function
    uint8_t reachdone;            // Everything it reaches is made and has been read
    uint8_t reachread;            // Its typed body was read for the functions it names or releases through: 'reachedges' holds them
    uint32_t nreachedges;
    struct FnDclNode **reachedges; // The functions its body names, and those a release in it runs, less those that already had 'reachdone' when it was read (reachdone never clears, so a replay skips them just as a fresh read would) (fnBodyDemandReach)
    uint8_t needstrust;           // '@needstrust': a call outside every 'trust' is reported (--report-trust kind 'needstrust'); its own body is not trusted (parser)
    uint8_t vouched;              // Written 'trust', or declared in a 'trust' block or struct: an 'extern' one is vouched safe to call (parser)
    uint8_t releasesknown;        // Flow's lists of what each exit releases are final: each local and parameter dropped somewhere carries VarLendReleased
    // What a generated include file records of a body it leaves out (shapeHeldRecord, '@heldwrites'):
    // does the held walk (shapeinfer.c) find, in that body or what it runs, a write through or a drop
    // of a held virtual reference. Bit 0: whatever the caller hands in; bit k+1: when parameter k is
    // held. 0 for a function with a body, and for a bodiless one nothing was found in
    uint32_t heldwrites;
    // What a generated include file records of a body it leaves out (shapeReshapeRecord, '@reshapes'): the
    // types of a value that body, or what it runs, reshapes through a global, each spelled as itypeSpellCat
    // does. NULL and 0 for a function with a body, and for a bodiless one that reshapes nothing so
    char **reshapekeys;
    uint32_t nreshapekeys;
} FnDclNode;

// Syntactic sugar: turn a body's last expression into an explicit return
void fnImplicitReturn(INode *rettype, BlockNode *blk);

// Whether a function is a compute entry point, '@compute(...)'
#define fnDclIsCompute(fn) ((fn)->compute[0] != 0)

// Why 'type' may not be in GPU memory -- a kernel's buffer, a '@workgroup'
// global -- or NULL when it may: 32-bit numbers, their atomics, and structs and
// fixed arrays of them. 'path' names the field or element at fault, appended to
// in place
const char *fnDclComputeData(INode *type, char *path, size_t size);

// Overloaded function/method declaration node.
// It is the namespace binding for an explicitly declared overload name.
// It has no type, value, or generated symbol: every executable implementation
// remains a separate FnDclNode found in 'overloads', bound to its own concrete name.
typedef struct FnOverloadDclNode {
    INodeHdr;
    Name *namesym;
    Nodes *overloads;             // Ordered list of FnDclNode candidates
} FnOverloadDclNode;

// Create a new function declaraction node. The tag is always FnDclTag; the
// second argument is the node's flags (FlagMethFld and friends)
FnDclNode *newFnDclNode(Name *namesym, uint16_t flags, INode *sig, INode *val);

// Create a new overloaded function/method declaration node
FnOverloadDclNode *newFnOverloadDclNode(Name *namesym);

// Append a concrete declaration to an overload set's ordered candidates,
// unless it is private and the set's name is public (ErrorPrivOverload)
void fnOverloadDclAdd(FnOverloadDclNode *ovlnode, FnDclNode *fnnode);

// Return a clone of a function/method declaration
INode *cloneFnDclNode(CloneState *cstate, FnDclNode *oldfn);
// The same in two steps: the copy with its original's signature and body, then those copied
FnDclNode *cloneFnDclShell(FnDclNode *oldfn);
void cloneFnDclFill(CloneState *cstate, FnDclNode *newnode, FnDclNode *oldfn);

void fnDclPrint(FnDclNode *fn);

void fnOverloadDclPrint(FnOverloadDclNode *fn);

// Whether an importer expands this function's body in its own object rather than
// calling a symbol: inline, generic, or a default or method that 'typenode' --
// the type or module trait whose braces declare it, or NULL -- copies. Name
// resolution asks it, and so does the include-file generator
int fnDclIsExpanded(FnDclNode *fndclnode, INode *typenode);

// Is this an initializer: a method whose 'self' is '&new', a reference to the
// memory its value is to be written into? A construction runs one, and so does
// an allocation, on a region's header and a permission's.
int fnDclIsInit(FnDclNode *fn);

/// Resolve all names in a function
void fnDclNameRes(NameResState *pstate, FnDclNode *name);

// Type checking a function's logic, does more than you might think:
// - Turn implicit returns into explicit returns
// - Perform type checking for all statements
// - Perform data flow analysis on variables and references
void fnDclTypeCheck(TypeCheckState *pstate, FnDclNode *fnnode);

// The signature half of fnDclTypeCheck alone, for a use that only compares signatures
void fnDclSigDemand(TypeCheckState *pstate, FnDclNode *fnnode);

// The body half of fnDclTypeCheck, once the signature is checked
void fnDclBodyCheck(TypeCheckState *pstate, FnDclNode *fnnode, int errorsOnEntry);

// Verify no two candidates of an overload set accept the same parameter signature.
// Candidates are not walked, as each is separately checked by its owning module or type.
void fnOverloadDclTypeCheck(TypeCheckState *pstate, FnOverloadDclNode *node);

#endif
