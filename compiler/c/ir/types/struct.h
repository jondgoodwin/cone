/** Handling for record-based types with fields
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef struct_h
#define struct_h

// Describes how some struct implements a virtual reference's vtable
typedef struct {
    INode *structdcl;          // struct that implements
    Nodes *methfld;            // specific methods and fields in same order as vtable
    Nodes *foldpaths;          // per slot: for a folded method, the fields (Nodes of FieldDclNode) its receiver is reached through; else NULL
    LLVMValueRef llvmvtablep;  // generates a pointer to the implemented vtable
} VtableImpl;

// Describes the virtual interface supported by some trait/struct.
// Its names are spelled at generation from 'trait' and each impl's struct (name.c).
typedef struct {
    INode *trait;              // the trait/struct whose virtual interface this is
    Nodes *methfld;            // list of public methods and then fields
    Nodes *impl;               // list of VtableImpl, for structs using this virtref
    LLVMTypeRef llvmvtable;    // for the vtable
    LLVMTypeRef llvmreftype;   // For the virtual reference, not the vtable
    LLVMValueRef llvmvtables;  // List of vtables
    LLVMValueRef llvmfnvtable; // A callable trait's vtable for a plain function: its one slot a stub calling it (NULL until a conversion needs it)
} Vtable;

// Field-containing types (e.g., struct, trait, etc.)
// - fields holds all owned fields, plus an enum's spliced into a variant
// - nodelist holds owned methods and static functions and variables
// - namespace is the dictionary of all owned and inherited named nodes
typedef struct StructNode {
    INsTypeNodeHdr;
    Name *namesym;
    DclInfo dclinfo;        // Owner and the facts that decide the linker symbol
    INode *basetrait;       // The abstraction this type is-a, or the enum a variant belongs to
    INode *extendsbase;     // The type expression an 'extends' names: a concrete base to enrich, or, on an enum, the enum whose variants join its set
    INode *extendsdcl;      // An enriched base's declaration, set once its members have been taken; NULL until then, and always NULL for an enum, which licenses no substitution
    Nodes *derived;         // If a closed, base trait, this lists all structs derived from it
    Nodes *traits;          // Every trait whose members were taken in (NULL if none)
    Nodes *siblings;        // A field-like node per type-body 'use': its 'vtype' the sibling named, its 'fold' what the clause admits (NULL if none)
    uint8_t vouchedis;      // Written 'is trust Sendable': the 'is' list is vouched for, so --report-trust lists no promise for it (parser)
    Nodes *condis;        // A generic type's 'is' entries with a condition, 'is Move if T is Move': a placeholder per entry, its 'vtype' the trait, its 'value' the condition; an instance meeting it takes the entry (NULL if none)
    Nodes *lifecycle;       // Unlowered copies of its 'final' and 'clone', set aside as its layout settles and before its methods are type checked, for an enrichment taken after that (NULL if none)
    NodeList fields;        // Ordered list of all fields
    Vtable *vtable;         // Pointer to vtable info (may be NULL)
    GenericInfo *genericinfo;     // Link to generic parms, etc (or NULL if not generic)
    LifeParms *lifeparms;   // The lifetimes it declares, apart from its type parameters (lifetime.h), or NULL
    int64_t tagnbr;         // If a tagged struct, the number in the tag field, read as 'tagstate' says
    DclSpans *spans;        // Where each member of its braces sits in its file, in the order parsed (dclspan.h); NULL for none
    uint8_t carriesborrow;  // itypeCarriesBorrow's remembered answer (CarriesBorrow*), once the type is checked
    uint8_t carriesending;  // itypeCarriesEndingBorrow's remembered answer (CarriesBorrow*), once the type is checked
    uint8_t carrieswritable; // itypeCarriesWritableBorrow's remembered answer (CarriesBorrow*), once the type is checked
    uint8_t holdstraced;    // itypeHoldsTraced's remembered answer (HoldsTraced*), once the type is checked
    uint8_t lends;          // What its element borrows cost it (StructLends), from its 'is' list at name resolution
    uint8_t shapeinf;       // Whether the compiler finds it shape-changing (ShapeInfer), for a type that declares none of the three (shapeinfer.h)
    uint8_t writersmade;    // The bodies a shape answer reads are made, for it and what it holds (shapeinfer.c, siPrepareWalk)
    uint8_t cannottrace;    // itypeCannotTrace's remembered answer (HoldsTraced*, read as "cannot be traced"), once the type is checked
    uint8_t holdsbarrier;   // itypeHoldsBarriered's remembered answer (HoldsTraced*, read as "holds a reference into a traced region with a write barrier")
    uint8_t holdsatomic;   // itypeHoldsAtomic's remembered answer (HoldsTraced*, read as "holds an atomic value"), once the type is checked
    uint8_t tagstate;       // Whether 'tagnbr' is settled yet, and whether it is below zero (TagState)
    uint8_t threadbound;    // itypeThreadBound's remembered answer (CarriesBorrow*, read as "bound to its thread"), once the type is checked
    uint8_t reflect;        // Declared '@reflect' (placeholder spelling): '#fields' lists its private fields to code outside its module too (fields.h)
    uint8_t mustuse;       // Declared '@mustUse': a statement that drops a value of it is warned (discard.h)
    uint8_t isunionc;       // Declared 'unionc', a C-style union: every field is at offset 0 (genltype.c)
    uint8_t callmut;        // On a callable trait (fnSigCallTrait): its '()' takes 'self: &mut', else 'self: &'
    struct FnSigNode *callsig;     // The signature a callable trait stands for; NULL for every other type
    struct GenericLateWhere *latewhere;  // An instance's members whose 'where' waits on an argument's layout, not yet decided (genericLateWhere); NULL once they are, and for every other type
    INode *instgeneric;     // An instance: the generic it was made from (row 1409: the bounds it is held to), else NULL
    Nodes *instargs;        // An instance: the type arguments it was made at
    struct StructNode *instfrom;   // The instance whose member check made this one (structInstanceNote); NULL for the first of a chain
    struct FnDclNode *instmeth;    // The member of instfrom whose check made it
    uint32_t instdepth;            // How many instances' member checks lie between it and the first of its chain
    int32_t memerrbase;            // The error count when its member check began, while one is running, else -1: the instances made while it has reported an error wait unchecked (structMembersRelease)
    uint8_t memlazy;             // Its members are not checked yet: a nested instance of a template already in its chain waits for a use (structMembersUse)
    uint8_t stepnext;            // Its 'is' list leads to an async generator's trait (actor.h)
    uint8_t floatrecord;           // Which walks of it may move it as one block (FloatRecordUse), 0 for none
    uint8_t floatalign;            // ... and, where one may, its alignment
    uint32_t floatsize;            // ... and its size, both in bytes
} StructNode;

// The bits of StructNode.floatrecord. A float record is made of floats only, with no padding, and the walk the
// compiler supplies for it offers the format its memory (core's serializeFloatRecord, deserializeFloatRecord)
enum FloatRecordUse {
    FloatRecordWrite = 1,   // Its 'serialize' is the float record's
    FloatRecordRead = 2     // ... and its 'deserialize'
};

// What a borrow one of its methods returns costs a container (StructNode.lends),
// as it declares it with a marker trait [Jon 26 Sep; names provisional]. A
// type declaring none keeps its receiver loaned while the borrow is used, the
// Rust way (the loan walk's pwCall). A no-loan kind keeps only its lifetime:
// it may not be moved, replaced or ended while the borrow is used, and nothing
// else is frozen. A type is shape-changing when it declares 'ShapeChanging' or
// the compiler finds it so (shapeinfer.h); a borrow of one, reached through a
// shared path, freezes that path (loanFreezeShared). A change through another
// name is not seen yet (corelib.c says why).
enum StructLends {
    LendsLoaned,            // declares none of them
    LendsShapeChanging,     // 'ShapeChanging': its elements may move
    LendsNoLoanMut,         // 'NoLoanMut': any borrow it returns loans nothing (an arena)
    LendsNoLoanRead         // 'NoLoanRead': a read-only borrow it returns loans nothing
};

// What the compiler found of whether a type that declares none of the three is
// shape-changing (StructNode.shapeinf; shapeinfer.h): not settled yet, being
// settled (a method of the type, checked on the way, asked again), or the
// answer
enum ShapeInfer {
    ShapeUnknown,
    ShapeAsking,
    ShapeNo,
    ShapeYes
};

// What StructNode.holdstraced remembers of whether a value of the type holds a
// traced reference where it sits: not yet known, being asked, or the answer.
// StructNode.holdsatomic remembers the same of an atomic value.
enum HoldsTraced {
    HoldsTracedUnknown,
    HoldsTracedAsking,
    HoldsTracedNo,
    HoldsTracedYes
};

// What StructNode.carriesborrow remembers of whether a value of the type may
// hold a borrowed reference: not yet known, being asked (a cycle reached it
// again), or the answer
enum CarriesBorrow {
    CarriesBorrowUnknown,
    CarriesBorrowAsking,
    CarriesBorrowNo,
    CarriesBorrowYes
};

// What StructNode.tagstate says of a variant's 'tagnbr'.
//
// A tag value may be anything the widest integer an enum declares can hold, u64's
// or i64's, and 64 bits hold either but not both at once: 0xFFFFFFFFFFFFFFFF and
// -1 are the same bits. Which one the value is gets kept here, so the check against
// the enum's integer type and the check for a value already taken each read the
// number the author meant.
//
// TagUnassigned is what the parser writes before looking for a value the author
// pinned, so that keeping a pinned value and assigning the next number in sequence
// are one test; nothing after that needs to know which a value was.
enum TagState {
    TagUnassigned,      // Not settled yet: 'tagnbr' means nothing
    TagNonNeg,          // Zero or above: 'tagnbr's bits read unsigned
    TagNegative         // Below zero: 'tagnbr' reads signed
};

// Give a variant the tag value after 'prior's, or zero when it is the first
void structTagFollow(StructNode *variant, StructNode *prior);

// Do two variants hold the same tag value? Never, while either is unsettled.
int structTagSame(StructNode *a, StructNode *b);

// A variant's tag value in decimal, as its author reads it, written into 'buf'
// (at least 24 bytes), which is returned
char *structTagText(StructNode *variant, char *buf);

typedef struct FieldDclNode FieldDclNode;

StructNode *newStructNode(Name *namesym);

// Set what its element borrows cost it (StructNode.lends) from its 'is' list
void structLendsDeclared(StructNode *node);

// A type declaring CarriesRegion declares an init, and each init ends with
// 'region *MemRegion'
void structCarriesRegionCheck(StructNode *node);

// A type declaring GcTraceElements (provisional) has a 'gcTraceElements' of the
// shape, giving a cursor over writable references to the values it holds, and it
// reaches every type argument that holds a traced reference
void structGcTraceElementsCheck(StructNode *node);
// The type of those values, or NULL where the type declares none or its
// gcTraceElements is not of the shape or not yet checked; and whether it declares
// one not yet checked
INode *structGcTraceElementsElem(StructNode *node);
int structGcTraceElementsPending(StructNode *node);

// Clone struct
INode *cloneStructNode(CloneState *cstate, StructNode *node);

// Map each function, static and overload name of 'original' to the member of
// 'copy' of the same name, for the clones made while the map is in force
void structCloneMapMembers(StructNode *original, StructNode *copy);

// Bind each alias a generic module's instance re-made for an enrichment
// (CloneState.enrichfix) to the member of the same name in the instance's copy
// of the base, once every declaration of the instance is copied
void structCloneEnrichFix(Nodes *fix);

// Add a field node to a struct type
void structAddField(StructNode *type, FieldDclNode *node);

void structPrint(StructNode *node);

// Name resolution of a struct type
void structNameRes(NameResState *pstate, StructNode *node);

// Resolve a type's declaration now, because another type's resolution needs its
// members complete. Returns 0 when the type is already being resolved.
int structNameResDemand(NameResState *pstate, StructNode *type);

// Rewrite the receiver of a call to a method 'type' holds by folding: '*objp'
// becomes the access to the field the name was folded through, recursing into
// that field's type where the name is folded there too. Nothing happens for a
// name the type declares itself.
// A name folded from a body the type lends ('use str via view') shifts the
// receiver by calling the lending method instead.
void structFoldReceiver(TypeCheckState *pstate, StructNode *type, Name *name, INode **objp, INode *lexnode);

// The body a type lends and folds in ('use str via view'), and the method it is
// lent through; NULL for a type that lends none
StructNode *structLentBody(StructNode *type);
Name *structLentVia(StructNode *type);

// '*objp', a value or a reference to a type that lends a body, becomes the
// borrow of the body that type's lending method gives
void structLendView(TypeCheckState *pstate, StructNode *type, INode **objp, INode *lexnode);

// Is this a method of an enum, with a body, whose receiver names the enum
// ('self: &Lamp', 'self: &mut Lamp', 'self Lamp')? Such a method is one function
// over the whole enum, not a default copied into each variant: a receiver written
// 'self: &' or 'self: &Self' is the variant's.
int structIsWholeEnumMethod(INode *meth);

// Is this method of a type the copy of an 'inline' default of a trait it declares?
// It is type checked when a call reaches it, not with the type.
int structIsInheritedInlineDefault(StructNode *node, FnDclNode *fn);

// Is this a method with a body that takes 'self' by value ('self', 'var self')?
// An enum's such method is copied into each variant and requires nothing of it.
int structTakesSelfByValue(INode *meth);

// Unwrap one hop: the declaration of the base this type names
StructNode *structBaseTraitDcl(StructNode *node);

// The enum a type is a variant of, or NULL where the type is not a variant of an
// enum (an enum itself, a trait, a plain struct, anything that is not a struct)
StructNode *structVariantEnum(INode *typedcl);

// Does this type's 'is' list name this trait (once it has been taken in)?
int structDeclaresTrait(StructNode *node, StructNode *trait);

// The default methods of a trait cloned into a type that does not declare it
// (a closure literal's hidden struct, which fills the trait's one required
// method), each unless the type has the name already
void structInheritDefaults(StructNode *node, StructNode *trait);

// The concrete type at the bottom of this type's 'extends' chain: the type
// itself where it enriches nothing. Two types substitute for each other exactly
// where this answers the same declaration for both -- which is what the
// declarations licensed, chain and siblings included, and never a coincidence of
// shape between two types that named no base.
StructNode *structExtendsRoot(StructNode *node);

// Do two type declarations substitute for each other because one enriches the
// other, or because both enrich one base? Nothing else answers yes.
int structExtendsEquiv(INode *type1, INode *type2);

// Would handing a value of 'fromtype' on as 'totype', by value, skip a finalizer?
// Answers the enrichment whose 'final' would not run, or NULL, and sets *basep to
// the type that would drop it instead. True where the two
// are an enrichment and its base (or two enrichments of one base) and the source
// has a 'final' the target lacks: the value is then dropped as the target, which
// runs none. An owning reference (Uni, Rc) of the one handed on as one of the
// other is the same handoff, and is answered through its pointee. A borrowed
// reference never is: the owner keeps its own type and its own drop.
StructNode *structEnrichFinalSkipped(INode *fromtype, INode *totype, StructNode **basep);

// The enum an 'extends' on an enum adds variants to, or NULL for anything else.
// The two are distinct types that do not substitute for each other in either
// direction, so nothing that answers substitution reads this.
StructNode *structEnumBaseDcl(StructNode *node);

// How many of this enum's variants are its copies of its base's: the first that
// many of its 'derived' list. No module holds them, so the extension's own type
// check and generation reach them.
uint32_t structEnumCopyCount(StructNode *node);

// The member of a generic base's instance standing for 'dcl', a member of the
// base's template that a bare name inside an extension's braces was bound to, as
// seen from 'where', the type whose function is being checked; NULL when 'where'
// extends no instance of that template
INode *structEnumBaseInstanceMember(INode *where, INode *dcl);

// Resolve an enum that extends another now, so its copies of its base's variants
// exist -- from anywhere, a function body included. Returns 0 when it is already
// being resolved.
int structEnumDemandSet(NameResState *pstate, StructNode *node);

// Does every value of this enum consist of nothing but its discriminant?
int structEnumIsTagOnly(StructNode *node);

// May the function being checked reach a private member of 'type' through any
// value because it is written in an extension of the enum 'type' belongs to?
// 'self' is granted apart from this, for every type.
int structEnumSeesPrivate(TypeCheckState *pstate, INode *type);

// May the code being checked reach a private member of 'type' through any
// value: because it is written in the module that declares the type, or in an
// extension of its enum (structEnumSeesPrivate)?
int structSeesPrivate(TypeCheckState *pstate, INode *type);
// Does the type say, in its own declaration, that it complies with the trait: by
// 'is', directly or through a trait that names it, or as a variant of the trait?
// 'depth' is 0 from outside.
int structDeclaresTraitTree(StructNode *strnode, StructNode *trait, int depth);

// Get bottom-most base trait for some trait/struct, or NULL if there is not one
StructNode *structGetBaseTrait(StructNode *node);

// Type check a struct type: its layout. Its members are checked once no layout
// is in flight.
void structTypeCheck(TypeCheckState *pstate, StructNode *name);
// The value `T()` gives a field of a struct declaring core's Default that names none
// and whose declaration gave no `= value`, or NULL (structFieldDefault)
INode *structFieldDefault(StructNode *node, FieldDclNode *field);

// An array type checked as a reference's target waits for its element's
// layout before it asks the element's size and takes its move and thread
// flags (arrayTypeCheck); a by-value use settles it at once (structTypeSettle)
void structArrayWait(TypeCheckState *pstate, INode *array);

// A layout of a type holding values by value begins, or ends. When the last one
// in flight ends, every variant still waiting is laid out and every waiting
// type's members are checked.
void structLayoutEnter(void);
void structLayoutExit(void);
// Instances made while another's members are checked form a chain, whose depth the
// queue of waiting member checks would otherwise hide from genericInstantiateEnter
int structInstanceNest(TypeCheckState *pstate, INode *errnode);
void structInstanceNote(TypeCheckState *pstate, INode *instance);
// Check the body of one method of 'node' made after its members were checked (fnbody.h)
void structBodyCheck(StructNode *node, FnDclNode *meth, int sigfailed);
// An instance whose members wait for a use (memlazy) is checked now: a call on it, or
// a construction ('construct') made outside the member check that created it
void structMembersUse(TypeCheckState *pstate, INode *type, int construct);
// Are this instance's members still unchecked, waiting for a use?
int structMembersLazy(INode *type);
// Is a layout in flight, so that no member may be checked yet?
int structLayoutInFlight(void);

// Is this type's layout still to finish -- a struct not yet laid out, or an
// enum with a variant not yet laid out -- so that whether its values move is
// not yet settled? (structTypeCheck decides it from the fields.)
int structLayoutUnsettled(INode *type);

// Remove a method from an instance of a generic type that was cloned with it:
// from the method list and the namespace, and from the overload set it joined
void structRetireMember(StructNode *instance, INode *member);

// The layout of a struct, an array or a tuple begins or ends: counted as above,
// and kept on the stack a by-value cycle is named from (structLayoutCycle)
void structLayoutBegin(INode *type);
void structLayoutEnd(void);

// Is a layout of a type holding values by value in flight, one this check is
// inside of? A function's signature is held as a layout in flight for the
// members queue's sake (fnDclTypeCheck) but holds nothing by value, so it sets
// the stack's base aside while it is checked (structValueHold, structValueRelease).
int structValueInFlight(void);
uint32_t structValueHold(void);
void structValueRelease(uint32_t base);

// A by-value cycle through 'root', which a size question found still being laid
// out ('entry' is root itself, or, for an enum, its variant in flight), asked
// through the types 'hops' (the field's type down to root, root excluded). The
// cycle as the message names it, "contains B contains A by value", or NULL where
// root is not on the stack.
char *structLayoutCycle(INode *root, INode *entry, INode **hops, uint32_t nhops);

// A reference's target is checked. While a layout is in flight a reference does
// not demand its target's layout: what it points at is resolved -- a name to its
// declaration, a generic's instance made -- and each struct reached is laid out
// once no layout is in flight, as is every check that reads one. See
// compiler/c/doc/phases/type-check.md, "A reference does not demand its target".
void structTargetEnter(void);
void structTargetExit(void);
int structTargetDeferring(void);
uint32_t structTargetSuspend(void);
void structTargetResume(uint32_t depth);

// Work deferred until every layout in flight is done: 'fn' is called with a
// copy of the walk state, 'node' and 'extra'. A layout is laid out ahead of every
// check (structDeferLayout); a check runs once no layout is waiting either
// (structDeferCheck), and before any type's members.
typedef void (*StructDeferFn)(TypeCheckState *pstate, INode *node, void *extra);
void structDeferLayout(TypeCheckState *pstate, StructDeferFn fn, INode *node, void *extra);
void structDeferCheck(TypeCheckState *pstate, StructDeferFn fn, INode *node, void *extra);

// A struct reached as a reference's target, not yet begun: laid out later
void structTargetWait(TypeCheckState *pstate, INode *node);

// A use is about to read this type's layout: lay out now whatever a reference
// left waiting in it, and finish an array whose element's size was waiting
void structTypeSettle(TypeCheckState *pstate, INode *type);

// Settle an enum's discriminant width from its variants' tag values, refusing a
// value too large for the integer type it declared
void structSetTagWidth(StructNode *node);

// Give an enum whose variants are laid out its drop, when any variant has
// something to do as it dies; and is this function a drop the compiler gave a
// struct or an enum, whose body generation builds?
void structSetEnumDropFn(StructNode *node);
int structIsGeneratedDropFn(INode *fn);

// Give an enum whose variants are laid out and carry fields the comparison its
// '==' calls, when each of those variants declares a '==': a static function of
// two references to the enum, comparing the tags and then the variant's own '=='.
// structEnumEqFn is that function, or NULL; structEnumVariantWithoutEq is the
// first variant that carries fields and declares no '==' (which is why there is
// none), or NULL; structVariantCarriesFields says whether a variant holds
// anything beyond its discriminant
void structSetEnumEqFn(StructNode *node);
FnDclNode *structEnumEqFn(StructNode *node);
StructNode *structEnumVariantWithoutEq(StructNode *node);
int structVariantCarriesFields(StructNode *variant);

// Is this variant declared as a type ('Ok(i32);')? It holds one field, the
// contents, which has no name a program can write (payloadName). The field is
// returned by structTypeVariantField, or NULL for any other variant.
int structIsTypeVariant(StructNode *variant);
FieldDclNode *structTypeVariantField(StructNode *variant);

// Type check an instance of a generic enum whose variants are already listed,
// leaving its discriminant's width to the caller
void structTypeCheckEnumInstance(TypeCheckState *pstate, StructNode *instance);

// The pointer field that makes an enum a bare pointer, null standing for its empty variant
// (an Option-shaped enum of a variant holding one pointer or reference and an empty one),
// or NULL when the enum is tagged. Generation lays such an enum out as the pointer.
FieldDclNode *structPointerField(StructNode *base);

// Populate the vtable for this struct
void structMakeVtable(StructNode *node);

// Populate the vtable implementation info for a struct ref being coerced to some trait
TypeCompare structVirtRefMatches(StructNode *trait, StructNode *strnode);
// After structVirtRefMatches answered yes: does the type fill a slot of the trait
// with a member private to its module that the code being checked cannot count?
int structVirtRefHidden(StructNode *trait, StructNode *strnode);
// Words for a fit refused for privacy alone: the first member of the type that
// would meet the trait's requirement but is private to its module, into 'buf',
// leading space included. Answer 1 with the words, 0 and an empty 'buf' if the
// refusal has another cause. The second spelling takes a reference to each.
int structPrivateWhy(char *buf, size_t size, StructNode *trait, StructNode *strnode);
int structPrivateRefWhy(char *buf, size_t size, INode *fromtype, INode *totype);
int structDefaultRefWhy(char *buf, size_t size, INode *fromtype, INode *totype);

// The first field 'trait' requires that 'strnode' (or, for a trait or enum, one of its
// implementers or variants, returned in 'offender' when given) holds under a different
// type than the trait gives it, or NULL when every field has exactly that type. A
// writable virtual reference needs NULL: it is invariant in its fields' types.
FieldDclNode *structVirtRefFieldVariant(StructNode *trait, StructNode *strnode, StructNode **offender);

// Will from-type coerce to to-struct (we know they are not the same)
// We can only do this for a same-sized trait supertype
TypeCompare structMatches(StructNode *to, INode *fromdcl, SubtypeConstraint constraint);

// Return a type that is the supertype of both type nodes, or NULL if none found
INode *structFindSuper(INode *type1, INode *type2);

// Return a type that is the supertype of both type nodes, or NULL if none found
// This is used by reference types, where same-sized is no longer a requirement
INode *structRefFindSuper(INode *type1, INode *type2);

#endif
