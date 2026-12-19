/** Handling for references
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"
#include <memory.h>
#include <stdio.h>
#include <string.h>

// Create a new reference type whose info will be filled in afterwards
RefNode *newRefNode(uint16_t tag) {
    RefNode *refnode;
    newNode(refnode, RefNode, tag);
    refnode->region = borrowRef;          // Default values
    refnode->perm = (INode*)roPerm;
    refnode->vtype = (INode*)unknownType;
    refnode->typeinfo = NULL;
    // Global lifetime until borrowTypeCheck infers one from what is borrowed.
    // Left uninitialized, the lifetime checks in assign.c and return.c read
    // whatever the allocator last held there.
    refnode->scope = 0;
    refnode->lifename = NULL;
    refnode->bound = NULL;
    refnode->marks = 0;
    refnode->capture = 0;
    refnode->plusSpelled = 0;
    refnode->bracketSpelled = 0;
    refnode->permImmDefault = 0;
    return refnode;
}

uint8_t refMarkOfName(Name *name) {
    if (name == sendableTraitName)
        return RefMarkSendable;
    if (name == shareableTraitName)
        return RefMarkShareable;
    if (name == shapeKeepingTraitName)
        return RefMarkShapeKeeping;
    return 0;
}

char *refMarkSpell(uint8_t mark) {
    return mark == RefMarkSendable ? "Sendable" : mark == RefMarkShareable ? "Shareable" : "ShapeKeeping";
}

void refMarksCat(char *buf, size_t size, uint8_t marks) {
    for (uint8_t mark = RefMarkSendable; mark <= RefMarkShapeKeeping; mark = (uint8_t)(mark << 1)) {
        if (marks & mark) {
            size_t used = strlen(buf);
            snprintf(buf + used, size - used, " + %s", refMarkSpell(mark));
        }
    }
}

// Does a reference to this type carry the length of what it points at, so that
// it is a pointer and a count where one to a Sized type is a pointer alone?
// The target decides, in every region and for a borrow alike. (A reference to
// a trait is fat too, but carries a vtable, and is its own kind of reference,
// VirtRefTag; a slice, ArrayRefTag, is a borrow's fat form for its elements.)
int refIsFat(RefNode *ref) {
    return ref->tag == RefTag && ref->vtexp && ref->vtexp != unknownType
        && itypeLenBodyElem(ref->vtexp) != NULL;
}

// 'Immutable' [Jon 6 Oct], rule one, the default permission: a reference to a
// type declaring Immutable, written with no permission, is 'imm' where any
// other borrow's is 'ro' and any other owner's 'uni'. So '&str' is '&imm str'
// and 'Rc[str]' copies, an 'imm' owner being one that may be aliased. Answers
// the permission to use for 'target', or NULL where the default stays. It
// stays forever: existing code never changes its meaning when rule two loosens.
INode *refImmutableDefaultPerm(INode *target) {
    return itypeIsImmutable(target) ? newPermUseNode(immPerm) : NULL;
}

// The permission an owner takes when none is written (refTypeCheck,
// refvirtTypeCheck): 'uni', or 'imm' where a thin reference's target declares
// Immutable (rule one). Whether 'ref' has it, for a type printed in a message.
int refOwnerPermIsDefault(RefNode *ref) {
    if (ref->region == NULL || !isTypeNode(ref->region) || itypeGetTypeDcl(ref->region) == (INode*)borrowRef
        || ref->perm == NULL || !isTypeNode(ref->perm))
        return 0;
    INode *perm = itypeGetTypeDcl(ref->perm);
    if (ref->tag == RefTag && ref->vtexp && isTypeNode(ref->vtexp) && itypeIsImmutable(ref->vtexp))
        return perm == (INode*)immPerm;
    return perm == (INode*)uniPerm;
}

// 'Immutable', rule two, the ban on mutation: a permission that writes through
// a path others share, 'mut', 'mut1' or a lock permission ('Arc[Mutex, str]'),
// is refused on a reference to a type declaring Immutable, written or
// inherited from a generic's argument. 'uni' is not refused: it is the one
// holder's, a 'final' receives its 'self' as it, and a unique owner of a str
// ('Uni[str]') is that alone, there being no write to make through a str.
// This is the rule a later loosening narrows (a 'uni' borrow of an owned 'str'
// given length-preserving methods) without touching rule one. Answers whether
// the permission is refused, after saying so.
int refImmutableBan(INode *lexnode, INode *perm, INode *target) {
    if (perm == NULL || perm == unknownType || !itypeIsImmutable(target))
        return 0;
    INode *permdcl = itypeGetTypeDcl(perm);
    if (permdcl != (INode*)mutPerm && permdcl != (INode*)mut1Perm && !permIsLock(permdcl))
        return 0;
    errorMsgNode(lexnode, ErrorImmutableWrite,
        "%s declares Immutable, so nothing changes it through a reference: '%s' is refused. Write no permission (a reference to it is 'imm'), or 'imm', 'ro' or 'opaq'.",
        itypeName(target), itypeName(perm));
    return 1;
}

// Allocate info for normalized reference type
void *refTypeInfoAlloc() {
    RefTypeInfo *refinfo = memAllocBlk(sizeof(RefTypeInfo));
    refinfo->llvmtyperef = NULL;
    refinfo->structype = NULL;
    refinfo->ptrstructype = NULL;
    return (void*)refinfo;
}

// Clone reference
INode *cloneRefNode(CloneState *cstate, RefNode *node) {
    RefNode *newnode = memAllocBlk(sizeof(RefNode));
    memcpy(newnode, node, sizeof(RefNode));
    newnode->region = cloneNode(cstate, node->region);
    newnode->perm = cloneNode(cstate, node->perm);
    // The callable trait a signature behind a virtual reference became is one
    // struct per signature (fnSigCallTrait): a reference to it is the same
    // reference in an instance, and a copy of the struct would be another type
    if (node->vtexp && node->vtexp->tag == StructTag && ((StructNode*)node->vtexp)->callsig != NULL)
        newnode->vtexp = node->vtexp;
    else
        newnode->vtexp = cloneNode(cstate, node->vtexp);
    // refNameRes decided type or borrow by asking whether the operand is a type,
    // and in a template '&T' asked that of a generic parameter, which is not
    // one -- so the template holds a borrow. Cloning stands in for name
    // resolution on an instance, and the operand is now the type argument, so
    // decide again. An operand that was not a type and now is can only have
    // come from substitution; the clone above has already re-decided an inner
    // one, which is what carries '&&T' and '&*T'.
    if (!isTypeNode(node->vtexp) && isTypeNode(newnode->vtexp)) {
        if (newnode->tag == BorrowTag || newnode->tag == AllocateTag)
            newnode->tag = RefTag;
        else if (newnode->tag == ArrayBorrowTag)
            newnode->tag = ArrayRefTag;
    }
    // A clone refers to something the original did not: cloning is how a trait's
    // method becomes an implementing type's and a generic's becomes an
    // instance's, and both repoint 'Self'. typeinfo is the normalized record for
    // the reference type, interned by what it refers to, and generation memoizes
    // the LLVM type on it -- so a copy holding the original's answers for the
    // original's pointee, and whichever type generated first named it for all of
    // them. The copy carries the original's TypeChecked mark, so refTypeCheck
    // will not revisit it; normalize here instead, against the pointee just
    // cloned above.
    if (newnode->typeinfo)
        newnode->typeinfo = typetblFind((INode*)newnode, refTypeInfoAlloc);
    return (INode *)newnode;
}

// Set type infection flags based on the reference's type parameters. Whether
// it is bound to its thread is not one of them: that is asked of the whole
// type when something crosses (refThreadBinds, itypeThreadBound).
void refAdoptInfections(RefNode *refnode) {
    if (refnode->perm == NULL || refnode->vtexp == unknownType)
        return;  // Wait until we have this info
    // A region slot naming something other than a type is reported by
    // refTypeCheck, and says nothing about moving
    if (!(permGetFlags(refnode->perm) & MayAlias)
        || (isTypeNode(refnode->region) && itypeIsMove(refnode->region)))
        refnode->flags |= MoveType;
}

// Is this type a read-only borrow, '&T', a slice or a virtual reference: a
// borrow that copies, so core's Clone is granted to it and its clone is the same
// borrow? Asks the permission itself (it may alias and may not write). Not
// '&mut' (which the compiler lets alias, so it copies, but which is not granted
// Clone: design chat's ruling) or '&uni', and not an owner such as Rc.
int refIsCopyBorrow(INode *type) {
    type = itypeGetTypeDcl(type);
    if (type->tag != RefTag && type->tag != ArrayRefTag && type->tag != VirtRefTag)
        return 0;
    RefNode *ref = (RefNode*)type;
    if (ref->perm == NULL)
        return 0;
    int flags = permGetFlags(ref->perm);
    return (flags & MayAlias) && !(flags & MayWrite)
        && itypeGetTypeDcl(ref->region) == borrowRef && !itypeIsMove(type);
}

// Whether a reference may cross to another thread, as far as the reference
// itself says: the thread check's rule, with what it points at asked
// separately (itypeThreadBound). In order:
// - A reference to a function points at code, which every thread shares.
// - A borrow never crosses: its lifetime is checked in one thread alone,
//   until scoped threads join inside it.
// - A traced reference never crosses while the collector is single threaded,
//   whatever its permission or its region declares.
// - An owner that cannot be aliased moves, taking its value with it: a 'uni'
//   owner of any region, and any owner of a 'Move' region ('Uni').
// - Any other owner may be shared: its permission must be RaceSafe ('imm',
//   'opaq'), and its region must declare ThreadSafe, so that its aliasRef and
//   dealiasRef may run on several threads at once ('Arc' does; 'Rc' does not).
// A lock permission is RaceSafe where it declares ThreadSafe (permGetFlags),
// so 'Arc[Mutex, T]' crosses where T does. A guard, the owner a borrow through
// one reads through (permHeld), is the borrow's and never crosses. Any other
// struct in the permission slot (refused, refLockCheck) is not RaceSafe.
RefBinds refThreadBinds(RefNode *ref) {
    if (ref->vtexp && isTypeNode(ref->vtexp) && itypeGetTypeDcl(ref->vtexp)->tag == FnSigTag)
        return RefCrossesAll;
    INode *region = ref->region && isTypeNode(ref->region) ? itypeGetTypeDcl(ref->region) : ref->region;
    if (region == borrowRef || permHeldKind(ref->perm))
        return RefBindsBorrow;
    if (regionIsTraced(ref->region))
        return RefBindsTraced;
    INode *perm = ref->perm && isTypeNode(ref->perm) ? itypeGetTypeDcl(ref->perm) : NULL;
    int permflags = perm && (perm->tag == PermTag || permIsLock(perm)) ? permGetFlags(perm) : 0;
    if (perm && perm->tag == PermTag && (!(permflags & MayAlias) || regionIsMove(ref->region)))
        return RefCrosses;
    if (!(permflags & RaceSafe))
        return RefBindsPerm;
    if (!regionIsThreadSafe(ref->region))
        return RefBindsShared;
    return RefCrosses;
}

// Does a copy of a reference of this kind write shared state without atomics?
// A borrow and a guard copy nothing. A traced reference is counted as one: it
// has no count, but a copy of it held in a local is a root the function links
// into the collector's one chain of frames (conestd's roots.cone, single
// threaded; a reference into an actor-local region is not counted, since each
// thread has a chain of its own and the actor's roots are found between its
// messages). A move owner (Uni) cannot be copied. Any other owner that may be
// aliased writes its count, which only a region declaring ThreadSafe makes
// atomic.
int refCountsPlain(RefNode *ref) {
    INode *region = ref->region && isTypeNode(ref->region) ? itypeGetTypeDcl(ref->region) : ref->region;
    if (region == NULL || region == borrowRef || permHeldKind(ref->perm))
        return 0;
    if (regionIsActorLocal(ref->region))
        return 0;
    if (regionIsTraced(ref->region))
        return 1;
    if (regionIsMove(ref->region))
        return 0;
    INode *perm = ref->perm && isTypeNode(ref->perm) ? itypeGetTypeDcl(ref->perm) : NULL;
    if (perm == NULL || perm->tag != PermTag || !(permGetFlags(perm) & MayAlias))
        return 0;
    return !regionIsThreadSafe(ref->region);
}

// May the reference write through a path several threads share? 'mut' and
// 'mut1' write, may be aliased and are not race-safe: Cone's '&mut' is shared
// mutable, so a '&mut' held in a struct writes through a '&' of the struct. A
// lock permission is race-safe where it is ThreadSafe, and 'uni' is the one
// holder's.
int refWritesShared(RefNode *ref) {
    INode *perm = ref->perm && isTypeNode(ref->perm) ? itypeGetTypeDcl(ref->perm) : NULL;
    if (perm == NULL || perm->tag != PermTag || permHeldKind(ref->perm))
        return 0;
    int flags = permGetFlags(perm);
    return (flags & MayWrite) && (flags & MayAlias) && !(flags & RaceSafe);
}

// Whether a borrow that lives for the whole program may cross to another
// thread, where the thread check allows it (StaticBorrow): it must be 'imm' or
// 'opaq' (many threads may read it, none writes) or 'uni' (it moves, and only
// one holder has it), never 'ro', which only stops this holder writing; and its
// lifetime must not be an invariant one, which is an arena's brand and not
// "forever". What it points at is asked separately, as for an owner. That the
// borrow does live for the whole program is the call's to check where a
// parameter is bounded ''static' (StaticVouched), the signature's where it is
// written so (StaticWritten).
StaticVerdict refStaticCrosses(RefNode *ref, StaticBorrow how) {
    // Where borrows are not let cross at large (StaticOff), one written ''static'
    // still does, as Rust's '&'static str' is Send: its data is global and
    // immutable. What a StaticOff walk remembers per struct is that strict answer.
    if ((how == StaticOff && ref->lifename != staticLifeName)
        || itypeGetTypeDcl(ref->region) != borrowRef || permHeldKind(ref->perm))
        return StaticNotBorrow;
    INode *perm = ref->perm && isTypeNode(ref->perm) ? itypeGetTypeDcl(ref->perm) : NULL;
    if (perm != (INode *)immPerm && perm != (INode *)opaqPerm && perm != (INode *)uniPerm)
        return StaticBadPerm;
    if (ref->lifename && lifeIsInvariant(ref->lifename))
        return StaticInvariant;
    if (how == StaticWritten && ref->lifename != staticLifeName)
        return StaticUnwritten;
    return StaticQualifies;
}

// Create a reference node based on fully-known type parameters
RefNode *newRefNodeFull(uint16_t tag, INode *lexnode, INode *region, INode *perm, INode *vtype) {
    RefNode *refnode = newRefNode(tag);
    if (lexnode)
        inodeLexCopy((INode*)refnode, lexnode);
    refnode->region = region;
    refnode->perm = perm;
    refnode->vtexp = vtype;
    refAdoptInfections(refnode);
    return refnode;
}

// Set the inferred value type of a reference
void refSetPermVtype(RefNode *refnode, INode *perm, INode *vtype) {
    refnode->perm = perm;
    refnode->vtexp = vtype;
    refAdoptInfections(refnode);
}

// Create a new ArrayDerefNode from an ArrayRefNode
RefNode *newArrayDerefNodeFrom(RefNode *refnode) {
    RefNode *dereftype = newRefNode(RefTag);
    dereftype->tag = ArrayDerefTag;
    dereftype->region = refnode->region;
    dereftype->perm = refnode->perm;
    dereftype->vtexp = refnode->vtexp;
    return dereftype;
}

// Serialize a pointer type
void refPrint(RefNode *node) {
    inodeFprint("&(");
    if (node->lifename)
        inodeFprint("%s ", &node->lifename->namestr);
    inodePrintNode(node->region);
    inodeFprint(" ");
    inodePrintNode((INode*)node->perm);
    inodeFprint(" ");
    inodePrintNode(node->vtexp);
    if (node->bound)
        inodeFprint(" + %s", &node->bound->namestr);
    if (node->marks & RefMarkSendable)
        inodeFprint(" + Sendable");
    if (node->marks & RefMarkShareable)
        inodeFprint(" + Shareable");
    if (node->marks & RefMarkShapeKeeping)
        inodeFprint(" + ShapeKeeping");
    inodeFprint(")");
}

// Name resolution of a reference node
void refNameRes(NameResState *pstate, RefNode *node) {
    inodeNameRes(pstate, &node->region);
    inodeNameRes(pstate, (INode**)&node->perm);
    inodeNameRes(pstate, &node->vtexp);

    // If this is not a reference type, turn it into a borrow/allocate constructor.
    // A pattern's reference is always a type: the name under it is bound at type
    // check, against the matched value, and may be unbound or mean a value until then.
    if (!isTypeNode(node->vtexp) && !castPatternPending(node->vtexp)) {
        if (node->tag == RefTag) {
            node->tag = node->region == (INode*)borrowRef ? BorrowTag : AllocateTag;
            // In a macro's body, a '&mut' of a plain parameter is refused here
            INode *perm = (INode*)node->perm;
            if (node->tag == BorrowTag && perm && isNameUseNode(perm)
                && ((NameUseNode*)perm)->dclnode == (INode*)mutPerm)
                macroChangeNameRes((INode*)node, node->vtexp, MacroChangePlace);
        }
        else if (node->region == (INode*)borrowRef)
            errorMsgNode((INode*)node, ErrorBadTerm, "May not borrow a virtual reference. Coerce from a regular ref.");
        else
            errorMsgNode((INode*)node, ErrorPlusAlloc,
                "An allocation is written 'Rc[mut, Rect](...)', the concrete type, and the reference coerces where a virtual one is wanted.");
    }
    // '&Array[T]' written out is the slice type, so it is the
    // slice's node from here on (the borrow of the body of a run-time length)
    else if (node->tag == RefTag && node->region == (INode*)borrowRef && node->vtexp->tag == FnCallTag) {
        FnCallNode *call = (FnCallNode*)node->vtexp;
        if ((call->flags & (FlagIndex | FlagRange)) == FlagIndex && call->methfld == NULL
            && call->args != NULL && call->args->used == 1 && isNameUseNode(call->objfn)
            && stdlibIsArrayBody(nameUseGetDcl((NameUseNode*)call->objfn))) {
            node->tag = ArrayRefTag;
            node->vtexp = nodesGet(call->args, 0);
            // A key is a plain reference. The parser refuses an invariant lifetime on
            // the retired '&[]', and could not on this spelling, which it reads as
            // a reference to a generic instance
            if (node->lifename && lifeIsInvariant(node->lifename))
                errorMsgNode((INode*)node, ErrorLifetimeInvariant,
                    "An invariant lifetime is on a plain reference, '&'=a T': a slice or a virtual reference does not take one.");
        }
    }
}

// An owning reference's region is a struct declaring 'is RegionRef': that is
// what says the compiler may call its methods at each reference event.
// A slot naming something other than a type (itypeTypeCheck has said so) is
// reported again here, where it was written, as no struct; the reference type
// is still hashed and asked about, which only a type may be, so the slot
// holds the error type from here on.
void refRegionCheck(INode **regionp) {
    INode *region = *regionp;
    if (region == borrowRef)
        return;
    if (!isTypeNode(region)) {
        errorMsgNode(region, ErrorInvType, "Reference's region must be a struct type.");
        *regionp = errorType;
        return;
    }
    INode *dcl = itypeGetTypeDcl(region);
    if (dcl->tag != StructTag)
        errorMsgNode(region, ErrorInvType, "Reference's region must be a struct type.");
    else if (!regionIsRegionRef(region))
        errorMsgNode(region, ErrorNotRegion, "%s is not a region: a region's annotation is a struct declaring 'is RegionRef'.",
            &((StructNode*)dcl)->namesym->namestr);
}

// 'RegionRef' is a check on a region's annotation, not a type a value has
static void refRefuseRegionRef(RefNode *node) {
    if (itypeGetTypeDcl(node->vtexp) == (INode*)regionRefTrait)
        errorMsgNode(node->vtexp, ErrorRegionRefUse,
            "RegionRef is not a type a value has: a region's annotation struct declares it with 'is', and nothing refers to it.");
}

// A managed reference type is written 'R[perm, T]', and so is the one an
// allocation names, 'R[perm, T](...)', so the older plus spelling of one,
// '+R-perm T', is refused where it was written. Reported once:
// a node reached twice says it once.
static void refRefusePlusType(RefNode *node) {
    if (!node->plusSpelled)
        return;
    node->plusSpelled = 0;
    Name *regname = isNameUseNode(node->region) ? ((NameUseNode*)node->region)->namesym : NULL;
    Name *permname = node->perm && isNameUseNode(node->perm) ? ((NameUseNode*)node->perm)->namesym : NULL;
    char *reg = regname ? &regname->namestr : "R";
    char *perm = permname ? &permname->namestr : "uni";
    errorMsgNode((INode*)node, ErrorPlusRefType,
        "A managed reference type is written '%s[%s, T]', and allocated '%s[%s, T](...)'.", reg, perm, reg, perm);
}

// Set by fnSigTypeCheck while it checks a signature's 'self', the one place
// '&new' may be written: an init's reference to memory not yet filled
int refAllowNewPerm = 0;

// Set by typeLitNewChecked while it checks the type a 'new' names, whose
// allocation is refused in GPU code as an allocation, so that the type is not
// refused again
int refNewTypeWritten = 0;

// An owning reference type written in GPU code, 'Uni[T]', 'Rc[T]', 'Arc[imm, T]',
// is refused: a GPU has no allocator, so nothing could own memory, and a kernel
// has only its locals and the buffers it is bound. A borrow, whose region is
// the borrow's own, is what a GPU has.
static void refGpuOwnerCheck(RefNode *node, int newtype) {
    if (!flowGpuRefuses((INode*)node) || newtype || itypeGetTypeDcl(node->region) == (INode*)borrowRef)
        return;
    errorMsgNode((INode*)node, ErrorGpuUnavailable,
        "In GPU code an owning reference cannot be written, '%s[...]': a GPU has no allocator, so nothing could own the memory. Keep the value in a local, or in a buffer the kernel is bound, and pass a borrow of it.",
        itypeName(node->region));
}

// Check what a reference, pointer or slice points at. A reference's size is its
// kind's, never its target's, so while a layout is in flight the target is
// resolved -- a name to its declaration, a generic's instance made -- and not
// laid out: what it reaches is laid out once no layout is in flight
// (structTargetWait). Answers whether the target is a type, as itypeTypeCheck
// does, and whether its layout may be waiting, in '*waiting'.
int refTargetTypeCheck(TypeCheckState *pstate, INode **targetp, int *waiting) {
    int defer = structValueInFlight();
    if (waiting)
        *waiting = defer;
    if (defer)
        structTargetEnter();
    int istype = itypeTypeCheck(pstate, targetp);
    if (defer)
        structTargetExit();
    return istype;
}

// What a key names lives in its arena, past every scope, so it holds no
// borrow. A generic's instance is judged where it is called (lifeKeyBorrow).
// Whether a type holds a borrow is read from its layout.
static void refKeyBorrowCheck(TypeCheckState *pstate, INode *node, void *extra) {
    RefNode *ref = (RefNode *)node;
    if (lifeIsInvariant(ref->lifename) && ref->instnode == NULL && itypeCarriesBorrow(ref->vtexp))
        errorMsgNode((INode*)ref, ErrorKeyBorrow,
            "A key names a value in its arena, which outlives every scope, so that value may hold no borrow: this one's type does.");
}

// A virtual reference's trait has its vtable built from its members and its
// known implementers, each laid out
static void refVtableBuild(TypeCheckState *pstate, INode *trait, void *extra) {
    structMakeVtable((StructNode *)trait);
}

// Type check a reference node
void refTypeCheck(TypeCheckState *pstate, RefNode *node) {
    int allownew = refAllowNewPerm;
    refAllowNewPerm = 0;
    int newtype = refNewTypeWritten;
    refNewTypeWritten = 0;
    // No permission written: the default, which rule one of Immutable replaces
    // below once the target is known
    int permunwritten = node->perm == unknownType;
    if (permunwritten)
        node->perm = newPermUseNode(node->vtexp->tag == FnSigTag ? opaqPerm :
        (node->region == borrowRef ? roPerm : uniPerm));
    refRefusePlusType(node);
    itypeTypeCheck(pstate, &node->region);
    refRegionCheck(&node->region);
    refGpuOwnerCheck(node, newtype);
    itypeTypeCheck(pstate, (INode**)&node->perm);
    refLockCheck(node);
    refSoleOwnerPermCheck(node);
    // A type checked once is not checked again, so this is said once
    if (itypeGetTypeDcl(node->perm) == (INode*)newPerm && (!allownew || node->region != borrowRef)) {
        errorMsgNode((INode*)node, ErrorPermNew,
            "'&new' is the permission of an init's self, a reference to memory not yet filled: 'fn init(self: &new, ...)'.");
        node->perm = newPermUseNode(uniPerm);
    }
    // A reference in a parameter position parses with no pointee, because
    // parseAmper leaves it to be inferred. Only a method's 'self' is ever
    // inferred, by parseFnSig, and it looks at the outer node only -- so a bare
    // '&' anywhere else arrives here still unknown, and genlType would hand
    // LLVMPointerType a NULL element type. Compare by pointer: errorType shares
    // this tag and means "already reported".
    if (node->vtexp == unknownType) {
        errorMsgNode((INode*)node, ErrorNoRefType, "A reference type must specify the type it refers to.");
        node->vtexp = errorType;
        return;
    }
    int waiting;
    if (refTargetTypeCheck(pstate, &node->vtexp, &waiting) == 0)
        return;
    // A borrow of the body of a run-time length, '&Array[T]' (reached here
    // through an alias, or built by the compiler; refNameRes retags the one
    // written out), is the slice
    if (node->tag == RefTag && itypeGetTypeDcl(node->region) == borrowRef && itypeIsArrayBody(node->vtexp)) {
        node->tag = ArrayRefTag;
        node->vtexp = itypeLenBodyElem(node->vtexp);
        refAdoptInfections(node);
        regionTracedRefNote(node);
        node->typeinfo = typetblFind((INode*)node, refTypeInfoAlloc);
        return;
    }
    // Immutable's two rules, each its own call
    INode *immperm = permunwritten ? refImmutableDefaultPerm(node->vtexp) : NULL;
    // A permission refused is reported once and stands as 'imm' after, so the
    // reference's uses check quietly
    if (immperm == NULL && !permunwritten && refImmutableBan((INode*)node, node->perm, node->vtexp))
        immperm = newPermUseNode(immPerm);
    if (immperm) {
        node->permImmDefault = permunwritten;
        node->perm = immperm;
        itypeTypeCheck(pstate, (INode**)&node->perm);
    }
    refRefuseRegionRef(node);
    refAdoptInfections(node);
    if (lifeIsInvariant(node->lifename) && node->instnode == NULL) {
        if (waiting)
            structDeferCheck(pstate, refKeyBorrowCheck, (INode*)node, NULL);
        else
            refKeyBorrowCheck(pstate, (INode*)node, NULL);
    }
    // Where a traced reference may be held, judged once every type is laid out
    regionTracedRefNote(node);

    // Normalize reference type and point to its metadata
    node->typeinfo = typetblFind((INode*)node, refTypeInfoAlloc);
}

// Type check a virtual reference node
void refvirtTypeCheck(TypeCheckState *pstate, RefNode *node) {
    if (node->perm == unknownType)
        node->perm = newPermUseNode(node->region == borrowRef ? roPerm : uniPerm);
    int newtype = refNewTypeWritten;
    refNewTypeWritten = 0;
    refRefusePlusType(node);
    itypeTypeCheck(pstate, &node->region);
    refRegionCheck(&node->region);
    refGpuOwnerCheck(node, newtype);
    itypeTypeCheck(pstate, (INode**)&node->perm);
    refLockCheck(node);
    refSoleOwnerPermCheck(node);
    int waiting;
    if (refTargetTypeCheck(pstate, &node->vtexp, &waiting) == 0)
        return;
    refRefuseRegionRef(node);
    refAdoptInfections(node);
    regionTracedRefNote(node);

    // A signature behind a virtual reference is the callable trait of that
    // signature, of the kind this reference's permission allows to be called
    // ('&<fn(i32) i32', 'Uni[fn(i32) i32]')
    INode *target = itypeGetTypeDcl(node->vtexp);
    if (target->tag == FnSigTag && ((FnSigNode*)target)->ccall) {
        errorMsgNode((INode*)node, ErrorFnRefConv,
            "A callable (`&<fn`, `Uni[fn]`) holds a closure, a Cone function or a struct with a `()`, and calls it in Cone's convention; `@c` marks a plain function reference, `&fn @c (...)`, one that C can be handed or hands over.");
        return;
    }
    if (target->tag == FnSigTag) {
        node->vtexp = (INode*)fnSigCallTrait(pstate, (FnSigNode*)target,
            (permGetFlags(node->perm) & MayWrite) != 0, (INode*)node);
    }

    StructNode *trait = (StructNode*)itypeGetTypeDcl(node->vtexp);
    if (trait->tag != StructTag || !(trait->flags & TraitType)) {
        errorMsgNode((INode*)node, ErrorInvType, "A virtual reference must be to a trait: a plain struct has no vtable. Name a trait the type meets and refer to that.");
        return;
    }

    // Build the Vtable info
    if (waiting)
        structDeferCheck(pstate, refVtableBuild, (INode*)trait, NULL);
    else
        structMakeVtable(trait);
}

// Compare two reference signatures to see if they are equivalent
int refIsSame(RefNode *node1, RefNode *node2) {
    // A key and a borrow are not one type: only a key's arena reaches what it
    // names. Which brand a key carries is compared where a value meets a type
    // (lifeBrandsCoerce), not here: a generic's instance serves every brand.
    return lifeIsInvariant(node1->lifename) == lifeIsInvariant(node2->lifename)
        && node1->marks == node2->marks
        && itypeIsSame(node1->vtexp,node2->vtexp)
        && permIsSame(node1->perm, node2->perm)
        && itypeIsSame(node1->region, node2->region);
}

// Calculate hash for a structural reference type
size_t refHash(RefNode *node) {
    // The type pointed at is 'vtexp'. On a reference type node 'vtype' is
    // permanently unknownType, so hashing it collapses every reference type
    // into one bucket. refIsSame compares vtexp, so this is what agrees with it.
    size_t hash = 5381 + node->tag + node->marks * 131;
    hash = ((hash << 5) + hash) ^ itypeHash(node->region);
    hash = ((hash << 5) + hash) ^ itypeHash(node->perm);
    return ((hash << 5) + hash) ^ itypeHash(node->vtexp);
}

// Compare two reference signatures to see if they are equivalent at runtime
int refIsRunSame(RefNode *node1, RefNode *node2) {
    return itypeIsSame(node1->vtexp, node2->vtexp)
        && itypeIsRunSame(node1->perm, node2->perm)
        && itypeIsRunSame(node1->region, node2->region);
}

// Will from region coerce to a to region
TypeCompare regionMatches(INode *to, INode *from, SubtypeConstraint constraint) {
    if (itypeIsSame(to, from))
        return EqMatch;
    if (to == borrowRef)
        return CastSubtype;
    return NoMatch;
}

// Would a reference held behind a readable reference, seen as 'to' in place of
// its own type 'from', be copied out by a read where its own type moves?
// '&Rc[mut, T]' from '&Rc[T]' is the case: 'Rc[T]' is 'uni', the only owner, and a
// read of 'Rc[mut, T]' copies, so a second owner of a value promised unique would
// come out of a borrow of the first. Not behind a reference the same coercion
// is a move, which consumes the source, and is sound.
int refHeldMoveSeenAsCopy(INode *to, INode *from) {
    INode *todcl = itypeGetTypeDcl(to);
    if (todcl->tag != RefTag && todcl->tag != ArrayRefTag && todcl->tag != VirtRefTag)
        return 0;
    return itypeIsMove(from) && !itypeIsMove(to);
}

// May a read-and-write borrow, or key, of a variant of an '@unsized' enum be
// seen as one of the enum? No whole value of such an enum is ever written
// (ErrorNoSize), so a store through the wider reference writes a common field,
// or a field or the whole of a variant reached by matching, and never changes
// which variant the value is. 'mut' and 'uni' borrows and keys only: an owner,
// and 'mut1', stay invariant.
static int refWidensToUnsizedEnum(RefNode *to, RefNode *from) {
    // A slice's elements are strided, so only a single value is widened
    if (to->tag != RefTag)
        return 0;
    INode *perm = itypeGetTypeDcl(to->perm);
    if (perm != (INode*)mutPerm && perm != (INode*)uniPerm)
        return 0;
    if (itypeGetTypeDcl(to->region) != borrowRef || itypeGetTypeDcl(from->region) != borrowRef)
        return 0;
    INode *todcl = itypeGetTypeDcl(to->vtexp);
    if (todcl->tag != StructTag || !(todcl->flags & EnumType) || (todcl->flags & SameSize))
        return 0;
    // Only a variant of this enum answers: another enum's, an extension's among
    // them, and another instance's of a generic enum, do not
    return itypeMatches(to->vtexp, from->vtexp, Regref) == CastSubtype;
}

// Will from-reference coerce to a to-reference (we know they are not the same)
TypeCompare refMatches(RefNode *to, RefNode *from, SubtypeConstraint constraint) {

    // A key is never a borrow, nor a borrow a key (refIsSame)
    if (lifeIsInvariant(to->lifename) != lifeIsInvariant(from->lifename))
        return NoMatch;

    // Start with matching the references' regions
    TypeCompare result = regionMatches(to->region, from->region, constraint);
    if (result == NoMatch)
        return NoMatch;

    // Now their permissions
    switch (permMatches(to->perm, from->perm)) {
    case NoMatch: return NoMatch;
    case CastSubtype: result = CastSubtype;
    default: break;
    }

    // Now we get to value-type (which might include lifetime).
    // The variance of this match depends on the mutability/read permission of the reference.
    // A lock permission's flags say neither, since its reference reaches no value
    // itself, but a borrow through it may write: it is asked as one that reads and writes
    TypeCompare match;
    switch (permIsLock(to->perm) ? MayRead | MayWrite : permGetFlags(to->perm) & (MayWrite | MayRead)) {
    case 0:
    case MayRead:
        if (refHeldMoveSeenAsCopy(to->vtexp, from->vtexp))
            return NoMatch;
        match = itypeMatches(to->vtexp, from->vtexp, Regref); // covariant
        break;
    case MayWrite:
        match = itypeMatches(from->vtexp, to->vtexp, Regref); // contravariant
        break;
    case MayRead | MayWrite:
        // Invariant, because a write through the reference must not leave a
        // different shape where a read expects this one. A variant seen as its
        // '@unsized' enum has no such write (refWidensToUnsizedEnum). An
        // enrichment and its base are the other exception: 'extends' may not touch
        // the fields, so neither adds state the other could break, and a write of
        // either through a reference to the other stores one representation.
        // CastSubtype rather than the permission's own answer, because the two
        // are still distinct types: the pointer has to be recast, or generation
        // passes a pointer to one where the function's signature says the other.
        if (itypeIsSame(to->vtexp, from->vtexp))
            return result;
        if (refWidensToUnsizedEnum(to, from))
            return CastSubtype;
        return structExtendsEquiv(to->vtexp, from->vtexp) ? CastSubtype : NoMatch;
    }
    switch (match) {
    case EqMatch:
        return result;
    case CastSubtype:
        return CastSubtype;
    case ConvSubtype:
        return constraint == Monomorph ? ConvSubtype : NoMatch;
    default:
        return NoMatch;
    }
}

// The first marker a virtual reference promises of its hidden value that 'type'
// is not, as a RefMark bit; 0 where it is each
uint8_t refMarksUnmet(uint8_t marks, INode *type, INode *trait) {
    if ((marks & RefMarkSendable) && !genericTypeIs(type, sendableTrait))
        return RefMarkSendable;
    if ((marks & RefMarkShareable) && !genericTypeIs(type, shareableTrait))
        return RefMarkShareable;
    if ((marks & RefMarkShapeKeeping) && type->tag == StructTag && trait && trait->tag == StructTag
            && shapeKeepsVia((StructNode*)type, (StructNode*)trait, NULL, 0) == ShapeKeepsNo) {
        shapeRefusedNote((StructNode*)type, (StructNode*)trait);
        return RefMarkShapeKeeping;
    }
    return 0;
}

// Will from reference coerce to a virtual reference (we know they are not the same)
TypeCompare refvirtMatchesRef(RefNode *to, RefNode *from, SubtypeConstraint constraint) {
    // Given this performs a runtime conversion to a completely different type, 
    // it does not make sense for monomorphization
    if (constraint == Monomorph)
        return NoMatch;

    // A key reaches nothing on its own, so it is never dispatched through
    if (lifeIsInvariant(from->lifename))
        return NoMatch;

    // Start with matching the references' regions
    TypeCompare result = regionMatches(to->region, from->region, constraint);
    if (result == NoMatch)
        return NoMatch;

    // A reference to a plain function is a callable of its signature: its
    // vtable's one '()' is a stub calling the function, which reads and changes
    // nothing, so it meets either kind of callable reference at any permission.
    // The function's signature meets the callable's as a method's meets a
    // trait's (fnSigMeets): a recast's difference, never a conversion, so the
    // stub passes the callable's values to the function as they are
    StructNode *totrait = (StructNode*)itypeGetTypeDcl(to->vtexp);
    INode *fromtarget = itypeGetTypeDcl(from->vtexp);
    if (fromtarget->tag == FnSigTag)
        return totrait->tag == StructTag && totrait->callsig && fnSigMeets((FnSigNode*)fromtarget, totrait->callsig)
            ? ConvSubtype : NoMatch;

    // Now their permissions
    switch (permMatches(to->perm, from->perm)) {
    case NoMatch: return NoMatch;
    case CastSubtype: result = CastSubtype;
    default: break;
    }

    // Handle value type without worrying about mutability-triggered variance
    // This is because a virtual reference "supertype" can never change the value's underlying type
    // (the fields it reaches are another matter: see the write test below)
    // Virtual references are based on structs/traits
    StructNode *tovtypedcl = (StructNode*)itypeGetTypeDcl(to->vtexp);
    StructNode *fromvtypedcl = (StructNode*)itypeGetTypeDcl(from->vtexp);
    if (tovtypedcl->tag != StructTag || fromvtypedcl->tag != StructTag)
        return NoMatch;

    // '+ Sendable' and '+ Shareable' promise what the hidden value is: a value
    // is made one only if its type is each
    if (refMarksUnmet(to->marks, (INode*)fromvtypedcl, (INode*)tovtypedcl))
        return NoMatch;

    // When value types are equivalent, ensure it is a closed, tagged trait.
    // The tag is needed to runtime select the vtable for the created virtual reference
    if (tovtypedcl == fromvtypedcl)
        return (fromvtypedcl->flags & HasTagField) ? ConvSubtype : NoMatch;

    // A closure whose '()' changes its state is not held by a callable reference
    // that only reads. (A trait's method is judged by its own 'self' against the
    // closure's, in structMapVtableImpl, as any struct's is.)
    ClosureInfo *closure = closureOfStruct((INode*)fromvtypedcl);
    if (closure && tovtypedcl->callsig && !(permGetFlags(to->perm) & MayWrite) && closureMethodMutates(closure))
        return NoMatch;

    // Use special structural subtyping logic to not only check compatibility,
    // but also to build vtable information
    switch (structVirtRefMatches((StructNode*)tovtypedcl, (StructNode*)fromvtypedcl)) {
    case EqMatch:
    case CastSubtype:
    case ConvSubtype:
        // The value's type cannot change, but a field of it can be stored into through
        // the trait: a reference that may write sees each field at exactly the trait's
        // type, while a read-only one may see a narrower field as the trait's wider type
        if ((permGetFlags(to->perm) & MayWrite)
            && structVirtRefFieldVariant((StructNode*)tovtypedcl, (StructNode*)fromvtypedcl, NULL))
            return NoMatch;
        // A method that may keep a borrowed parameter where the trait's says nothing of keeping
        if (fnSigVrefKeepRefusal((StructNode*)tovtypedcl, (StructNode*)fromvtypedcl))
            return NoMatch;
        // A member private to another module fills no slot from here
        if (structVirtRefHidden((StructNode*)tovtypedcl, (StructNode*)fromvtypedcl))
            return NoMatch;
        return ConvSubtype;  // Creating a virtual reference is always a conversion
    default:
        return NoMatch;
    }
}

// Will from virtual reference coerce to a virtual reference (we know they are not the same)
TypeCompare refvirtMatches(RefNode *to, RefNode *from, SubtypeConstraint constraint) {
    // For now, there is no supported way to convert a virtual ref from one value type to another
    // This could change later, maybe for monomorphization or maybe for runtime coercion
    if (!itypeIsSame(to->vtexp, from->vtexp))
        return NoMatch;

    // A reference promising more of the value behind it is not made of one
    // promising less; it drops a promise freely
    if (to->marks & ~from->marks)
        return NoMatch;

    // However, region, permission and lifetime can be supertyped
    // Note: mutability variance on value type should be invariant, since underlying subtype won't change
    TypeCompare match = refMatches(to, from, constraint);
    // (the two are distinct types with one layout: recast, never the same type)
    return match == EqMatch && to->marks != from->marks ? CastSubtype : match;
}

// The type two references (thin, virtual or slice, alike) meet as when they
// differ only in permission: one with the least permission both coerce to, and
// the shorter of their lifetimes. Borrows and owners of one region meet alike,
// and each is coerced to it as to a written type, so an owner that coercion
// moves ('uni' to 'mut') is moved by the branch giving it. NULL when they differ
// in anything else (region, what is pointed at, a virtual reference's promises),
// when either is a key, whose brand says more than a lifetime, or when no
// permission is common
INode *refPermJoin(INode *type1, INode *type2) {
    RefNode *typ1 = (RefNode *)itypeGetTypeDcl(type1);
    RefNode *typ2 = (RefNode *)itypeGetTypeDcl(type2);

    if (typ1->tag != typ2->tag
        || itypeGetTypeDcl(typ1->region) != itypeGetTypeDcl(typ2->region)
        || lifeIsInvariant(typ1->lifename) || lifeIsInvariant(typ2->lifename)
        || typ1->marks != typ2->marks || typ1->bound != typ2->bound
        || !itypeIsSame(typ1->vtexp, typ2->vtexp))
        return NULL;
    PermNode *perm = permJoin(typ1->perm, typ2->perm);
    if (perm == NULL)
        return NULL;

    RefNode *join = newRefNodeFull(typ1->tag, (INode*)typ1, typ1->region,
        newPermUseNode(perm), typ1->vtexp);
    // The representation is that of either: a static permission occupies no bytes
    join->typeinfo = typ1->typeinfo;
    // The higher number is the shorter-lived band. A name is read only on a
    // signature's own types, so one the two do not share is not carried
    join->scope = typ1->scope > typ2->scope ? typ1->scope : typ2->scope;
    join->lifename = typ1->lifename == typ2->lifename ? typ1->lifename : NULL;
    join->bound = typ1->bound;
    join->marks = typ1->marks;

    // Both must coerce to it as they would to any wanted type
    if (itypeMatches((INode*)join, (INode*)typ1, Coercion) == NoMatch
        || itypeMatches((INode*)join, (INode*)typ2, Coercion) == NoMatch)
        return NULL;
    return (INode*)join;
}

// Return a type that is the supertype of both type nodes, or NULL if none found
INode *refFindSuper(INode *type1, INode *type2) {
    RefNode *typ1 = (RefNode *)itypeGetTypeDcl(type1);
    RefNode *typ2 = (RefNode *)itypeGetTypeDcl(type2);

    if (itypeGetTypeDcl(typ1->region) != itypeGetTypeDcl(typ2->region))
        return NULL;
    if (itypeGetTypeDcl(typ1->perm) != itypeGetTypeDcl(typ2->perm))
        return refPermJoin(type1, type2);

    INode *vtexp = structRefFindSuper(typ1->vtexp, typ2->vtexp);
    if (vtexp == NULL)
        return NULL;

    // The join is a thin pointer at the part of each value the pointee names, so
    // only two thin borrows make one. An owner's release is by the type it
    // owns (the virtual owner, 'Rc[Trait]', carries that and is made only where
    // it is written), and a virtual reference is two words
    if (typ1->tag != RefTag || typ2->tag != RefTag || itypeGetTypeDcl(typ1->region) != borrowRef)
        return NULL;
    // Each value must be one of the pointee named: structRefFindSuper answers
    // with the first's immediate base, which the second need not share
    if (itypeMatches(vtexp, typ1->vtexp, Regref) == NoMatch || itypeMatches(vtexp, typ2->vtexp, Regref) == NoMatch)
        return NULL;

    RefNode *join = newRefNodeFull(RefTag, (INode*)typ1, typ1->region, typ1->perm, vtexp);
    // The band and a name the two share, as refPermJoin keeps them
    join->scope = typ1->scope > typ2->scope ? typ1->scope : typ2->scope;
    join->lifename = typ1->lifename == typ2->lifename ? typ1->lifename : NULL;
    join->bound = typ1->bound;
    join->marks = typ1->marks;
    // A write through the join stores into whichever arm was taken, so writing
    // borrows meet only where each arm coerces to the join as to a written type.
    // refMatches' exceptions to invariance are then the only ones here too: a
    // variant as its '@unsized' enum, and an enrichment and its base
    if ((permGetFlags(typ1->perm) & MayWrite)
        && (itypeMatches((INode*)join, (INode*)typ1, Coercion) == NoMatch
            || itypeMatches((INode*)join, (INode*)typ2, Coercion) == NoMatch))
        return NULL;
    return (INode*)join;
}

// What to add to the refusal of two types with no type in common, where they are
// references to two types sharing a base trait: both types, the trait, and why
// that is not enough. Empty for any other pair
const char *refNoSuperWhy(char *buf, size_t size, INode *type1, INode *type2) {
    buf[0] = '\0';
    RefNode *typ1 = (RefNode *)itypeGetTypeDcl(type1);
    RefNode *typ2 = (RefNode *)itypeGetTypeDcl(type2);
    if (typ1->tag != typ2->tag || (typ1->tag != RefTag && typ1->tag != VirtRefTag)
        || itypeGetTypeDcl(typ1->region) != itypeGetTypeDcl(typ2->region)
        || itypeGetTypeDcl(typ1->perm) != itypeGetTypeDcl(typ2->perm)
        || itypeIsSame(typ1->vtexp, typ2->vtexp))
        return buf;
    StructNode *struct1 = (StructNode *)itypeGetTypeDcl(typ1->vtexp);
    StructNode *struct2 = (StructNode *)itypeGetTypeDcl(typ2->vtexp);
    if (struct1->tag != StructTag || struct2->tag != StructTag)
        return buf;
    StructNode *trait = structGetBaseTrait(struct1);
    if (trait == NULL || trait != structGetBaseTrait(struct2))
        return buf;

    char name1[200] = "";
    char name2[200] = "";
    itypeSpellCat(name1, sizeof(name1), type1, 0);
    itypeSpellCat(name2, sizeof(name2), type2, 0);
    // Writing borrows of two types are not met, and writing the base type where
    // the value goes is refused too
    int writes = typ1->tag == RefTag && itypeGetTypeDcl(typ1->region) == borrowRef
        && (permGetFlags(typ1->perm) & MayWrite);
    char writewhy[100] = "";
    if (writes)
        snprintf(writewhy, sizeof(writewhy), "a '&%s' doesn't convert to one of a base",
            &((PermNode*)itypeGetTypeDcl(typ1->perm))->namesym->namestr);
    const char *why = typ1->tag == VirtRefTag ? "virtual references to two types are not joined"
        : itypeGetTypeDcl(typ1->region) != borrowRef ? "owners of two types are not joined"
        : writes ? writewhy
        : "the first type's own base is not one the second has";
    // A closed enum has no owning virtual reference to write
    const char *hint = typ1->tag == RefTag && !writes && !(trait->flags & EnumType)
        ? " Say what the value is to be where it is written, naming the trait." : "";
    snprintf(buf, size, " '%s' and '%s' share the base trait %s, but %s.%s",
        name1, name2, &trait->namesym->namestr, why, hint);
    return buf;
}
