/** Region type handling - a region is a struct declaring 'is RegionRef'
 * @file
 *
 * A region -- the head of a managed reference type, 'Rc' in 'Rc[mut, T]' -- is an ordinary struct that
 * declares the built-in trait 'RegionRef'. The compiler knows no region by
 * name. What it knows is the methods a region may declare, each found by name
 * and each optional, and it calls them at the reference events it alone can
 * see: 'alloc' and 'init' when 'R[perm, T](...)' allocates, 'aliasRef' when a copy of an
 * owning reference becomes another owner, 'dealiasRef' when an owner goes away,
 * and 'free' once the value is dead. What a region leaves out says what it
 * does, and whether it declares 'Move' says whether a copy is a move and an
 * owner's going a death. A region that also declares 'Traced' has its
 * references found by tracing: each type's record carries a trace that hands
 * every such reference a value holds to the region's 'mark', and where such a
 * reference may be held is restricted to where a collector can find it. One
 * that also declares 'writeBarrier' is handed each of its references stored
 * into memory that is not a local, as the store happens.
 * compiler/c/doc/nodes/module.md, "What a region is", has the contract.
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"

#include <stdio.h>
#include <string.h>

// The struct a reference's region slot names, or NULL for a borrowed
// reference's region or anything that is not a struct
static StructNode *regionDcl(INode *region) {
    if (region == NULL || region->tag == BorrowRegTag || !isTypeNode(region))
        return NULL;
    INode *dcl = itypeGetTypeDcl(region);
    return dcl->tag == StructTag ? (StructNode*)dcl : NULL;
}

// Does this struct declare 'is RegionRef'?
static int regionStructIsRegionRef(StructNode *strnode) {
    return structDeclaresTrait(strnode, regionRefTrait);
}

int regionIsRegionRef(INode *region) {
    StructNode *strnode = regionDcl(region);
    return strnode != NULL && regionStructIsRegionRef(strnode);
}

// Does this name, written in an 'is' list, name 'RegionRef'?
static int regionNamesRegionRef(INode *named) {
    if (named == NULL || !isNameUseNode(named))
        return 0;
    NameUseNode *name = (NameUseNode*)named;
    if (name->dclnode)
        return name->dclnode == (INode*)regionRefTrait;
    return name->namesym == regionRefTrait->namesym;
}

// Does this struct's 'is' list name 'RegionRef', as it was written? Asked of a
// managed reference type's head, 'Rc' in 'Rc[mut, Node]', during name
// resolution, which decides type or value before the region's own declaration
// need have been resolved: until it is, 'traits' is empty, and the list is
// still where the parser left it, the first name in 'basetrait' and the rest
// as mixin fields (parseStruct).
int regionStructWritesRegionRef(StructNode *strnode) {
    if (strnode == NULL || strnode->tag != StructTag)
        return 0;
    if (regionStructIsRegionRef(strnode) || regionNamesRegionRef(strnode->basetrait))
        return 1;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&strnode->fields, cnt, nodesp)) {
        if (((*nodesp)->flags & IsMixin) && (*nodesp)->tag == FieldDclTag
            && regionNamesRegionRef(((FieldDclNode*)*nodesp)->vtype))
            return 1;
    }
    return 0;
}

FnDclNode *regionMethod(INode *region, Name *name) {
    StructNode *strnode = regionDcl(region);
    if (strnode == NULL)
        return NULL;
    INode *meth = iNsTypeFindFnField((INsTypeNode*)strnode, name);
    return meth && meth->tag == FnDclTag ? (FnDclNode*)meth : NULL;
}

int regionIsCounted(INode *region) {
    return regionIsRegionRef(region) && regionMethod(region, aliasRefMethodName) != NULL;
}

// The region ref's own move-ness: 'is Move' marks the struct MoveType, which is
// what every reference type into it asks (refAdoptInfections)
int regionIsMove(INode *region) {
    return regionIsRegionRef(region) && itypeIsMove(region);
}

int regionIsOwning(INode *region) {
    return regionIsRegionRef(region);
}

int regionReleaseActs(INode *region) {
    return regionIsOwning(region)
        && (regionMethod(region, dealiasRefMethodName) != NULL || regionIsMove(region));
}

// Whether any struct of this compile declared 'is RegionRef, Traced', set as
// each region is checked (regionRefCheck). Until one has, no reference is
// traced, and the placement rules have nothing to look for.
static int regionTracedDeclared = 0;

void regionTracedSeen(void) {
    regionTracedDeclared = 1;
}

int regionTracedAnywhere(void) {
    return regionTracedDeclared;
}

// Whether any struct of this compile declares 'Traced' without 'ActorLocal': a
// region whose references a collector may have to find on a stack (a Gc). Until
// one does, an erased value holds nothing a stack's roots need find.
static int regionCollectedDeclared = 0;

void regionCollectedSeen(void) {
    regionCollectedDeclared = 1;
}

int regionCollectedAnywhere(void) {
    return regionCollectedDeclared;
}

int regionIsTraced(INode *region) {
    StructNode *strnode = regionDcl(region);
    return strnode != NULL && structDeclaresTrait(strnode, tracedTrait) && regionStructIsRegionRef(strnode);
}

int regionIsPtrU8(RefNode *ptrnode) {
    if (ptrnode->tag != PtrTag)
        return 0;
    NbrNode *nbrnode = (NbrNode*)itypeGetTypeDcl(ptrnode->vtexp);
    if (nbrnode != u8Type)
        return 0;
    return 1;
}

// Does this method take 'nparms' parameters, the first 'self: &uni R', the
// receiver every region method but 'alloc' and 'init' takes: a unique borrow
// of the region's header?
static int regionIsSelfRef(FnDclNode *meth, StructNode *region, uint32_t nparms) {
    if (!(meth->flags & FlagMethFld))
        return 0;
    FnSigNode *sig = (FnSigNode*)itypeGetTypeDcl(meth->vtype);
    if (sig->parms->used != nparms)
        return 0;
    RefNode *selftype = (RefNode*)itypeGetTypeDcl(iexpGetTypeDcl(nodesGet(sig->parms, 0)));
    return selftype->tag == RefTag && selftype->region == borrowRef
        && itypeGetTypeDcl(selftype->perm) == (INode*)uniPerm
        && itypeGetTypeDcl(selftype->vtexp) == (INode*)region;
}

// Does this method return nothing?
static int regionMethReturnsNothing(FnDclNode *meth) {
    return itypeGetTypeDcl(((FnSigNode*)itypeGetTypeDcl(meth->vtype))->rettype)->tag == VoidTag;
}

// Check the shape of 'aliasRef', 'dealiasRef' or 'free' where the region
// declares it: '(self: &uni R)', returning bool for 'dealiasRef' and nothing for
// the others
static void regionCheckSelfMeth(StructNode *region, Name *name, int retbool) {
    INode *member = iNsTypeFindFnField((INsTypeNode*)region, name);
    if (member == NULL)
        return;
    int ok = member->tag == FnDclTag && regionIsSelfRef((FnDclNode*)member, region, 1);
    if (ok) {
        INode *rettype = itypeGetTypeDcl(((FnSigNode*)itypeGetTypeDcl(((FnDclNode*)member)->vtype))->rettype);
        ok = retbool ? rettype == (INode*)boolType : rettype->tag == VoidTag;
    }
    if (ok)
        return;
    if (retbool)
        errorMsgNode(member, ErrorRegionMeth,
            "A region's dealiasRef must be declared 'fn dealiasRef(self: &uni %s) bool': it is handed the header, and answers whether the owner that went was the last.",
            &region->namesym->namestr);
    else
        errorMsgNode(member, ErrorRegionMeth,
            "A region's %s must be declared 'fn %s(self: &uni %s)': it is handed the header, and returns nothing.",
            &name->namestr, &name->namestr, &region->namesym->namestr);
}

// Check the shape of 'aliasCheck' where the region declares it: '(self: &uni R)'
// returning u32, the count of owners after the overflow check
static void regionCheckAliasCheck(StructNode *region) {
    INode *member = iNsTypeFindFnField((INsTypeNode*)region, aliasCheckMethodName);
    if (member == NULL)
        return;
    int ok = member->tag == FnDclTag && regionIsSelfRef((FnDclNode*)member, region, 1)
        && itypeGetTypeDcl(((FnSigNode*)itypeGetTypeDcl(((FnDclNode*)member)->vtype))->rettype) == (INode*)u32Type;
    if (!ok)
        errorMsgNode(member, ErrorRegionMeth,
            "A region's aliasCheck must be declared 'fn aliasCheck(self: &uni %s) u32': it is handed the header, and answers the count of owners after checking it cannot overflow.",
            &region->namesym->namestr);
}

// Is this parameter a '*usize': the slot a reference is stored in?
static int regionIsSlotParm(INode *parm) {
    INode *type = itypeGetTypeDcl(iexpGetTypeDcl(parm));
    return type->tag == PtrTag && itypeGetTypeDcl(((StarNode*)type)->vtexp) == (INode*)usizeType;
}

// Is 'mark' of one of the two shapes a trace calls: '(self: &uni R, slot
// *usize)', or '(self: &uni R, slot *usize, perm u32, mode u32)', returning
// nothing? The slot is where the reference being traced is stored, so a
// collector that moves what it points at can rewrite it. The longer shape is
// how a region asks to be told, with each reference, its permission and the
// mode its trace was called in (regionMarkTakesContext).
static int regionMarkShapeOk(FnDclNode *meth, StructNode *region) {
    if (!regionMethReturnsNothing(meth))
        return 0;
    int nparms = regionIsSelfRef(meth, region, 2) ? 2 : regionIsSelfRef(meth, region, 4) ? 4 : 0;
    if (nparms == 0)
        return 0;
    FnSigNode *sig = (FnSigNode*)itypeGetTypeDcl(meth->vtype);
    if (!regionIsSlotParm(nodesGet(sig->parms, 1)))
        return 0;
    return nparms == 2
        || (itypeGetTypeDcl(iexpGetTypeDcl(nodesGet(sig->parms, 2))) == (INode*)u32Type
            && itypeGetTypeDcl(iexpGetTypeDcl(nodesGet(sig->parms, 3))) == (INode*)u32Type);
}

// Check the shape of 'visit' where a region declares it: '(self: &uni R, mode
// u32) bool', answering whether this is the first visit in the collection whose
// epoch is 'mode'
static void regionCheckVisit(StructNode *region) {
    INode *member = iNsTypeFindFnField((INsTypeNode*)region, visitMethodName);
    if (member == NULL)
        return;
    int ok = member->tag == FnDclTag && regionIsSelfRef((FnDclNode*)member, region, 2);
    if (ok) {
        FnSigNode *sig = (FnSigNode*)itypeGetTypeDcl(((FnDclNode*)member)->vtype);
        ok = itypeGetTypeDcl(iexpGetTypeDcl(nodesGet(sig->parms, 1))) == (INode*)u32Type
            && itypeGetTypeDcl(sig->rettype) == (INode*)boolType;
    }
    if (!ok)
        errorMsgNode(member, ErrorRegionMeth,
            "A region's visit must be declared 'fn visit(self: &uni %s, mode: u32) bool': it is handed the header of a value a trace reached and the collection's epoch, and answers whether this is the first time in it.",
            &region->namesym->namestr);
}

// May a trace pass through an owning reference into this region, to the value
// it holds? A single-owner region (Move) is reached once; a region with
// several owners must say, by 'visit', whether a value was reached already, or a
// value reached twice, or round a cycle, would be traced again and again.
int regionCanPassTrace(INode *region) {
    StructNode *strnode = regionDcl(region);
    if (strnode == NULL)
        return 0;
    return (strnode->flags & MoveType) || regionMethod(region, visitMethodName) != NULL;
}

// A region declaring 'Traced' promises a 'mark' for its trace to call, and a
// collector for values it frees one owner at a time would be a contradiction:
// 'Move' says each value's one owner decides its death.
static void regionCheckTraced(StructNode *region) {
    regionTracedDeclared = 1;
    char *name = &region->namesym->namestr;
    if (region->flags & MoveType)
        errorMsgNode((INode*)region, ErrorRegionSet,
            "Region %s is Move, one owner per value whose going is the value's death, but declares Traced, a collector finding what is still reached. A traced region is not Move.",
            name);
    INode *member = iNsTypeFindFnField((INsTypeNode*)region, markMethodName);
    if (member == NULL) {
        errorMsgNode((INode*)region, ErrorTracedMark,
            "Region %s declares Traced, so its trace hands it each reference it finds, through a method it has not declared: 'fn mark(self: &uni %s, slot: *usize)', or 'fn mark(self: &uni %s, slot: *usize, perm: u32, mode: u32)'.",
            name, name, name);
        return;
    }
    if (member->tag != FnDclTag || !regionMarkShapeOk((FnDclNode*)member, region))
        errorMsgNode(member, ErrorRegionMeth,
            "A traced region's mark must be declared 'fn mark(self: &uni %s, slot: *usize)', or 'fn mark(self: &uni %s, slot: *usize, perm: u32, mode: u32)' to be told each reference's permission and the trace's mode: it is handed the header of what the reference points at and the slot the reference is stored in (to rewrite, if what it points at moves), and returns nothing.",
            name, name);
    // Optional: a collector that marks while the program runs hears of every
    // store of one of its references that no root will show it
    INode *barrier = iNsTypeFindFnField((INsTypeNode*)region, writeBarrierMethodName);
    if (barrier && (barrier->tag != FnDclTag || !regionIsSelfRef((FnDclNode*)barrier, region, 1)
        || !regionMethReturnsNothing((FnDclNode*)barrier)))
        errorMsgNode(barrier, ErrorRegionMeth,
            "A traced region's writeBarrier must be declared 'fn writeBarrier(self: &uni %s)': it is handed the header of what was stored, and returns nothing.",
            name);
}

// Does the traced region declare 'writeBarrier'? A region that is not traced
// may have a method of the name: it is an ordinary one the compiler never
// calls, as 'mark' is.
int regionHasBarrier(INode *region) {
    return regionIsTraced(region) && regionMethod(region, writeBarrierMethodName) != NULL;
}

// Check a static 'alloc' of a shape the compiler calls: a usize, the whole
// allocation's size with the header in it, and optionally the value type's
// record ('ty *TypeRecord'), returning '*u8' (null for failure). Which shape it
// has is how a region asks for the record: the compiler passes one only to an
// 'alloc' that takes it (regionAllocTakesRecord).
static void regionCheckAlloc(FnDclNode *allocmeth) {
    FnSigNode *allocsig = (FnSigNode*)itypeGetTypeDcl(allocmeth->vtype);
    uint32_t nparms = allocsig->parms->used;
    NbrNode *sizetype = nparms >= 1 ? (NbrNode *)itypeGetTypeDcl(iexpGetTypeDcl(nodesGet(allocsig->parms, 0))) : NULL;
    if (nparms < 1 || nparms > 2 || sizetype != usizeType
        || (nparms == 2 && !typeRecordIsPtr(((VarDclNode *)nodesGet(allocsig->parms, 1))->vtype))) {
        errorMsgNode((INode*)allocmeth, ErrorBadAlloc,
            "Region alloc method takes 'size: usize', and may take the value's type record after it: 'fn alloc(size: usize, ty: *TypeRecord) *u8'.");
        return;
    }
    RefNode *rettype = (RefNode*)itypeGetTypeDcl(allocsig->rettype);
    if (!regionIsPtrU8(rettype))
        errorMsgNode((INode*)allocmeth, ErrorBadAlloc, "Region alloc method must return *u8.");
}

// Check an 'init' of the shape the compiler calls: 'fn init(self: &new)', which
// allocation runs on the header in place, right after 'alloc'. That it takes
// 'self: &new' and returns nothing is every struct's init's rule, reported
// where the method is checked (fnDclTypeCheck); what is the region's own is
// that it takes nothing else.
static void regionCheckInit(FnDclNode *initmeth, StructNode *region) {
    if (!fnDclIsInit(initmeth))
        return;
    FnSigNode *initsig = (FnSigNode*)itypeGetTypeDcl(initmeth->vtype);
    if (initsig->parms->used != 1)
        errorMsgNode((INode*)initmeth, ErrorBadAlloc, "Region init method may not have parameters but self.");
}

// Hold a struct that declares 'is RegionRef' to what that promises: each region
// method it declares has the shape the compiler calls it with. Run once, at the
// declaration, after its methods are type checked, so a malformed region is
// reported whether or not anything allocates from it.
//
// Every method is optional, and an absent one means its operation does not
// happen [Jon 25 Sep, 26 Sep]; no combination is refused for what it leaves
// out. One owner per value is said explicitly, by 'is Move' [Jon 26 Sep]:
// - no 'aliasRef': a copy of a reference calls nothing. It is a move where the
//   region is 'Move' ('Uni'), and free where it is not (a collector's shape).
// - no 'dealiasRef': an owner going away asks nothing. Where the region is
//   'Move', every owner's going is the value's death. Where it is not, the
//   going does nothing: the value never dies by an owner, and the compiler
//   never frees it -- the region owns death, in its own loop.
// - 'dealiasRef': every owner's going asks it, and its true is the death.
// - no 'free': the memory is not given back a value at a time.
// - no 'alloc': nothing allocates from the region (refused at the allocation,
//   regionAllocTypeCheck), and an 'init' it has is never called.
// The refusals are contradictions: 'Move' says one owner, 'aliasRef' another,
// and 'Traced' a collector; and 'Traced' without the 'mark' it promises.
void regionRefCheck(StructNode *node) {
    StructNode *base = structBaseTraitDcl(node);
    if ((node->flags & (TraitType | EnumType)) || (base != NULL && (base->flags & EnumType))) {
        errorMsgNode((INode*)node, ErrorRegionRefUse,
            "Only a struct may declare 'is RegionRef': a region's annotation is a concrete type whose methods the compiler calls.");
        return;
    }

    INode *allocmember = iNsTypeFindFnField((INsTypeNode*)node, allocMethodName);
    if (allocmember && allocmember->tag != FnDclTag)
        errorMsgNode(allocmember, ErrorBadAlloc, "Region alloc must be a static method: 'fn alloc(size: usize) *u8', or 'fn alloc(size: usize, ty: *TypeRecord) *u8'.");
    else if (allocmember)
        regionCheckAlloc((FnDclNode*)allocmember);

    INode *initmember = iNsTypeFindFnField((INsTypeNode*)node, initMethodName);
    if (initmember && initmember->tag != FnDclTag)
        errorMsgNode(initmember, ErrorBadAlloc, "Region init must be one method filling the header in place: 'fn init(self: &new)'.");
    else if (initmember)
        regionCheckInit((FnDclNode*)initmember, node);

    regionCheckSelfMeth(node, aliasRefMethodName, 0);
    regionCheckSelfMeth(node, dealiasRefMethodName, 1);
    regionCheckSelfMeth(node, freeMethodName, 0);
    regionCheckAliasCheck(node);
    regionCheckVisit(node);

    // Judged by the method: a member of the name that is not one was reported
    // above, and is no operation the compiler calls
    if (regionMethod((INode*)node, aliasRefMethodName) && (node->flags & MoveType))
        errorMsgNode((INode*)node, ErrorRegionSet,
            "Region %s is Move, one owner per value, but declares aliasRef, which makes another. A counted region is not Move; a single-owner one declares no aliasRef.",
            &node->namesym->namestr);

    if (structDeclaresTrait(node, tracedTrait))
        regionCheckTraced(node);
}

// 'Traced' says something only of a region ref
void regionTracedUseCheck(StructNode *node) {
    if (structDeclaresTrait(node, tracedTrait) && !regionIsRegionRef((INode*)node))
        errorMsgNode((INode*)node, ErrorTracedUse,
            "Only a region ref may declare Traced, a struct declaring 'is RegionRef, Traced': it says the region's references are traced, and %s is no region ref.",
            &node->namesym->namestr);
}

int regionIsThreadSafe(INode *region) {
    StructNode *strnode = regionDcl(region);
    return strnode != NULL && structDeclaresTrait(strnode, threadSafeTrait) && regionStructIsRegionRef(strnode);
}

// 'ThreadSafe' says something only of a region ref, or of a lock permission
// (whose caller does not ask this)
void regionThreadSafeUseCheck(StructNode *node) {
    if (structDeclaresTrait(node, threadSafeTrait) && !regionIsRegionRef((INode*)node))
        errorMsgNode((INode*)node, ErrorThreadSafeUse,
            "Only a region ref or a lock permission may declare ThreadSafe, a struct declaring 'is RegionRef, ThreadSafe' or 'is LockPermission, ThreadSafe': it says several threads may hold owners of one of the region's values at once, or take the lock, and %s is neither.",
            &node->namesym->namestr);
}

// Is this region slot's type a traced region ref declaring 'ActorLocal'? Its
// references stay in the one actor that made them and are collected only between
// that actor's messages, so they may be made and held inside an actor
// (itypeHoldsCollected), and a read-only one is Shareable (refCountsPlain).
int regionIsActorLocal(INode *region) {
    StructNode *strnode = regionDcl(region);
    return strnode != NULL && structDeclaresTrait(strnode, actorLocalTrait) && regionStructIsRegionRef(strnode)
        && structDeclaresTrait(strnode, tracedTrait);
}

// 'ActorLocal' says something only of a traced region ref
void regionActorLocalUseCheck(StructNode *node) {
    if (!structDeclaresTrait(node, actorLocalTrait))
        return;
    if (!regionIsRegionRef((INode*)node) || !structDeclaresTrait(node, tracedTrait))
        errorMsgNode((INode*)node, ErrorActorLocalUse,
            "Only a traced region ref may declare ActorLocal, a struct declaring 'is RegionRef, Traced, ActorLocal': it says the region's collector runs between the messages of the one actor that holds every reference into it, and %s is not a traced region ref.",
            &node->namesym->namestr);
}

// Does the region's 'alloc' take the value type's record as well as the size?
// Only a region whose 'alloc' asks is handed one, so a region that does not
// ask (Uni, Rc) is called exactly as it would be if records did not exist
int regionAllocTakesRecord(INode *region) {
    FnDclNode *allocmeth = regionMethod(region, allocMethodName);
    if (allocmeth == NULL)
        return 0;
    FnSigNode *allocsig = (FnSigNode*)itypeGetTypeDcl(allocmeth->vtype);
    return allocsig->parms->used == 2;
}

// Does the traced region's 'mark' take each reference's permission and the
// trace's mode after the header?
int regionMarkTakesContext(INode *region) {
    FnDclNode *markmeth = regionMethod(region, markMethodName);
    if (markmeth == NULL)
        return 0;
    FnSigNode *marksig = (FnSigNode*)itypeGetTypeDcl(markmeth->vtype);
    return marksig->parms->used == 4;
}

// At an allocation, 'R[perm, T](...)': the region is a RegionRef (refTypeCheck reports
// one that is not) whose 'alloc' the compiler can call
void regionAllocTypeCheck(INode *region) {
    StructNode *strnode = regionDcl(region);
    if (strnode == NULL || !regionStructIsRegionRef(strnode))
        return;
    if (iNsTypeFindFnField((INsTypeNode*)strnode, allocMethodName) == NULL)
        errorMsgNode(region, ErrorBadAlloc, "Region %s cannot allocate: it declares no alloc static method.",
            &strnode->namesym->namestr);
}

// ---- Where a traced reference may be held ------------------------------------
//
// A traced reference may be held only where a collector can find it: a local,
// a parameter, a temporary, a value inline in one of those, or a value a traced
// region allocated. The places it may not go are each refused where they are
// written: an owning reference of a region that is not traced to a value
// holding one (rule 1), a global (rule 2), and raw memory placed by
// mem.writeRaw or mem.moveRaw -- an arena's, a pool's, a collection's block
// (rule 4). What a traced region allocates may not hold a borrow (rule 3), must
// be reached by a single reference (rule 5), and may sit behind no permission
// that takes room (rule 6).
//
// Whether a type holds a traced reference is known only once it and every type
// it holds inline are laid out, which a reference type met inside the struct it
// points at ('next Rc[Node]') is not. So each place a rule looks at is noted as
// type check meets it, and all are judged once type check has finished
// (regionTracedCheckAll), when every answer is final. A compile declaring no
// traced region judges none.

typedef enum {
    TracedAtRef,        // An owning reference type: rules 1, 3, 5 and 6
    TracedAtGlobal,     // A global or static: rule 2
    TracedAtRaw,        // A call of mem.writeRaw or mem.moveRaw: rule 4
    TracedAtRoot        // A local or parameter, a root the collector finds
} TracedAt;

typedef struct {
    INode *node;        // What was written: the reference type, the variable, the intrinsic
    INode *where;       // Where to report it
    INode *type;        // The type asked about: the value, the variable's, the type argument
    TracedAt at;
    int nested;         // A raw move asked for through a generic's body, reported where the generic was instanced
} TracedPlace;

static TracedPlace *regionTracedPlaces = NULL;
static uint32_t regionTracedCnt = 0;
static uint32_t regionTracedMax = 0;

static void regionTracedNote(TracedAt at, INode *node, INode *where, INode *type) {
    if (regionTracedCnt == regionTracedMax) {
        uint32_t newmax = regionTracedMax ? regionTracedMax * 2 : 64;
        TracedPlace *places = (TracedPlace *)memAllocBlk(newmax * sizeof(TracedPlace));
        if (regionTracedCnt)
            memcpy(places, regionTracedPlaces, regionTracedCnt * sizeof(TracedPlace));
        regionTracedPlaces = places;
        regionTracedMax = newmax;
    }
    TracedPlace *place = &regionTracedPlaces[regionTracedCnt++];
    place->node = node;
    place->where = where;
    place->type = type;
    place->at = at;
    place->nested = 0;
}

// A reference type is checked: an owning one is noted for the rules. Its
// region, permission and pointee are type checked already.
void regionTracedRefNote(RefNode *node) {
    if (regionIsRegionRef(node->region))
        regionTracedNote(TracedAtRef, (INode*)node, (INode*)node, node->vtexp);
}

// A global or a static is checked: noted for rule 2
void regionTracedGlobalNote(VarDclNode *var) {
    regionTracedNote(TracedAtGlobal, (INode*)var, (INode*)var, var->vtype);
}

// A local or a parameter is checked: a root, found by the collector through
// its type's trace
void regionTracedRootNote(VarDclNode *var) {
    regionTracedNote(TracedAtRoot, (INode*)var, (INode*)var, var->vtype);
}

// A call of mem.writeRaw or mem.moveRaw is checked: noted for rule 4, reported
// where the program asked for it -- through a collection's generic body, at the
// collection's instance in the program's own source, the outermost place that
// asked, since that is where a traced type argument was chosen. A method of a
// type declaring GcTraceElements is exempt: its gcTraceElements is how a collector
// reaches what the method places.
void regionTracedRawCall(TypeCheckState *pstate, FnCallNode *call, FnDclNode *fndcl) {
    IntrinsicNode *intrinsic = (IntrinsicNode *)fndcl->value;
    if (intrinsic->intrinsicFn != WriteRawIntrinsic && intrinsic->intrinsicFn != MoveRawIntrinsic
        && intrinsic->intrinsicFn != MoveRawIntoIntrinsic)
        return;
    // The T of 'writeRaw[T](p *T, ...)' or 'moveRaw[T](dst *T, ...)', read from the
    // instance's signature, which is concrete
    FnSigNode *sig = (FnSigNode *)itypeGetTypeDcl(fndcl->vtype);
    if (sig->tag != FnSigTag || sig->parms->used == 0)
        return;
    INode *ptrtype = itypeGetTypeDcl(((VarDclNode *)nodesGet(sig->parms, 0))->vtype);
    if (ptrtype->tag != PtrTag)
        return;
    INode *typearg = ((StarNode *)ptrtype)->vtexp;
    if (itypeGetTypeDcl(typearg)->tag == GenVarDclTag)
        return;
    if (pstate->typenode && pstate->typenode->tag == StructTag
        && structDeclaresTrait((StructNode *)pstate->typenode, gcTraceElementsTrait))
        return;
    INode *where = (INode *)call;
    while (where->instnode != NULL && where->instnode != where)
        where = where->instnode;
    regionTracedNote(TracedAtRaw, (INode*)fndcl, where, typearg);
    regionTracedPlaces[regionTracedCnt - 1].nested = where != (INode *)call;
}

// A type as a diagnostic names it: itypeName, except that an owning reference
// is spelled out, 'R[T]' or 'R[perm, T]' (itypeSpellCat's rule: the permission
// is left out where it is the default), since the type argument a rule
// complains of is so often one. Good until the next call.
static char *regionTracedTypeName(INode *type) {
    static char buf[256];
    INode *dcl = itypeGetTypeDcl(type);
    if (dcl->tag != RefTag || regionDcl(((RefNode *)dcl)->region) == NULL)
        return itypeName(type);
    RefNode *ref = (RefNode *)dcl;
    Name *permname = inodeGetName(itypeGetTypeDcl(ref->perm));
    if (refOwnerPermIsDefault(ref))
        snprintf(buf, sizeof(buf), "%s[%s]", &regionDcl(ref->region)->namesym->namestr, itypeName(ref->vtexp));
    else
        snprintf(buf, sizeof(buf), "%s[%s, %s]", &regionDcl(ref->region)->namesym->namestr,
            permname ? &permname->namestr : "?", itypeName(ref->vtexp));
    return buf;
}

// Rules 1, 3, 5 and 6, on an owning reference type
static void regionTracedJudgeRef(RefNode *node, INode *where) {
    StructNode *region = regionDcl(node->region);
    char *regname = &region->namesym->namestr;
    if (!regionIsTraced(node->region)) {
        // A trace passes through an owning reference to the value it holds
        // (itypeHoldsTraced), unless it cannot: the region must be single-owner
        // or say whether a value was reached already ('visit'), a collector that
        // marks while the program runs hears of stores, which a value behind an
        // owner does not make, and what is behind must itself be traceable
        // (an actor's state is found by the actors runtime wherever it keeps it:
        // the block it lives in is not a place a traced reference hides in)
        if (!itypeHoldsTracedPlaced(node->vtexp) || !itypeCannotTrace((INode*)node))
            return;
        if (!regionCanPassTrace(node->region))
            errorMsgNode(where, ErrorTracedHeld,
                "A reference into %s may not point at %s, which holds a traced reference: %s has several owners and declares no 'visit', so a trace could not tell whether it had reached a value already, and would follow a cycle round forever. Declare 'fn visit(self: &uni %s, mode: u32) bool' to be traced through.",
                regname, regionTracedTypeName(node->vtexp), regname, regname);
        else if (itypeHoldsBarriered(node->vtexp))
            errorMsgNode(where, ErrorTracedHeld,
                "A reference into %s may not point at %s, which holds a reference into a traced region declaring writeBarrier: that collector marks while the program runs, hearing of each store of one of its references, and a value stored behind %s is not one it would hear of. A traced reference may be held in a local, a parameter, or a value a traced region allocates.",
                regname, regionTracedTypeName(node->vtexp), regname);
        else
            errorMsgNode(where, ErrorTracedHeld,
                "A reference into %s may not point at %s, which holds a traced reference and cannot be traced: it holds a raw pointer to a value that may hold one, or an array body of them, that no GcTraceElements reaches.",
                regname, regionTracedTypeName(node->vtexp));
        return;
    }
    // What a traced region allocates is traced by its type's record: a value
    // that cannot be traced would hide what it holds
    if (itypeHoldsTraced(node->vtexp) && itypeCannotTrace(node->vtexp))
        errorMsgNode(where, ErrorTraceRoot,
            "A reference into %s may not point at %s, which holds a traced reference and cannot be traced: it holds a raw pointer to a value that may hold one, or an owner a trace cannot pass through, that no GcTraceElements reaches.",
            regname, regionTracedTypeName(node->vtexp));
    if (node->tag != RefTag) {
        errorMsgNode(where, ErrorTracedRefKind,
            "%s is traced, and its trace follows a single reference '%s[T]' only: the value type behind a virtual reference is not where it could find it.",
            regname, regname);
        return;
    }
    // A struct in the permission slot that is no lock permission was refused
    // where the type was checked (refLockCheck)
    INode *perm = itypeGetTypeDcl(node->perm);
    if (permIsLock(perm)) {
        errorMsgNode(where, ErrorTracedPerm,
            "%s is traced, and a lock permission, %s, is not built on a traced region: its collector finds each value right after the region's header, where the lock would be, and counts no owners for a borrow's guard.",
            regname, itypeName(perm));
        return;
    }
    if (itypeHoldsBorrow(node->vtexp))
        errorMsgNode(where, ErrorTracedBorrow,
            "A reference into %s may not point at %s, which holds a borrowed reference: a traced value lives as long as it is reached, past any lifetime a borrow is checked against, and its trace cannot see a borrow.",
            regname, regionTracedTypeName(node->vtexp));
}

// Rule 4, on an instance of mem.writeRaw or mem.moveRaw. One asked for
// through a generic's body -- a collection's -- is reported at the program's
// own instantiation, once however many raw moves that body makes.
static void regionTracedJudgeRaw(TracedPlace *place, uint32_t index) {
    FnDclNode *fndcl = (FnDclNode *)place->node;
    if (!itypeHoldsTracedPlaced(place->type))
        return;
    for (uint32_t i = 0; i < index; ++i) {
        TracedPlace *prior = &regionTracedPlaces[i];
        if (prior->at == TracedAtRaw && prior->where == place->where && prior->node != place->node
            && itypeHoldsTracedPlaced(prior->type))
            return;
    }
    if (place->nested)
        errorMsgNode(place->where, ErrorTracedRaw,
            "What this instantiates would place %s, which holds a traced reference, in raw memory no collector traces (by mem.%s, as an arena, a pool or a collection places its values). A type that holds values this way says how a collector reaches them: it declares GcTraceElements, and a 'gcTraceElements' giving a cursor over a writable reference to each. A traced reference may also be held in a local, a parameter, or a value a traced region allocates.",
            regionTracedTypeName(place->type), &fndcl->namesym->namestr);
    else
        errorMsgNode(place->where, ErrorTracedRaw,
            "mem.%s would place %s, which holds a traced reference, in raw memory no collector traces (an arena's, a pool's, a collection's block), unless the method placing it belongs to a type that declares GcTraceElements, and a 'gcTraceElements' giving a cursor over a writable reference to each value it holds. A traced reference may also be held in a local, a parameter, or a value a traced region allocates.",
            &fndcl->namesym->namestr, regionTracedTypeName(place->type));
}

// Judge every place noted while type check ran, now that every type is laid
// out and each answer is final. Called once, when type check has finished.
void regionTracedCheckAll() {
    uint32_t cnt = regionTracedCnt;
    regionTracedCnt = 0;
    if (!regionTracedDeclared)
        return;
    for (uint32_t i = 0; i < cnt; ++i) {
        TracedPlace *place = &regionTracedPlaces[i];
        if (place->type == NULL || place->type == errorType || place->type == unknownType)
            continue;
        switch (place->at) {
        case TracedAtRef:
            regionTracedJudgeRef((RefNode *)place->node, place->where);
            break;
        case TracedAtGlobal:
            if (itypeHoldsTraced(place->type))
                errorMsgNode(place->where, ErrorTracedGlobal,
                    "%s is a global, and its type %s holds a traced reference, which no collector finds in a global. A traced reference may be held in a local, a parameter, or a value a traced region allocates.",
                    &((VarDclNode *)place->node)->namesym->namestr, regionTracedTypeName(place->type));
            break;
        case TracedAtRaw:
            regionTracedJudgeRaw(place, i);
            break;
        case TracedAtRoot: {
            // An owning reference is judged where it is written (a traced one
            // for its value, any other for passing the trace through it)
            INode *dcl = itypeGetTypeDcl(place->type);
            if (dcl->tag == RefTag || dcl->tag == ArrayRefTag || dcl->tag == VirtRefTag)
                break;
            if (itypeHoldsTraced(place->type) && itypeCannotTrace(place->type))
                errorMsgNode(place->where, ErrorTraceRoot,
                    "%s holds a traced reference, and its type %s cannot be traced: it holds a raw pointer to a value that may hold one, or an owner a trace cannot pass through, and no GcTraceElements reaches what it points at. A type that holds values this way declares GcTraceElements, and a 'gcTraceElements' giving a cursor over a writable reference to each.",
                    &((VarDclNode *)place->node)->namesym->namestr, regionTracedTypeName(place->type));
            break;
        }
        }
    }
}
