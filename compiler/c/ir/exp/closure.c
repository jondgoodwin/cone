/** Handling for closure literals
 *
 * See closure.h. In the order a literal passes through the compiler:
 *
 * - The parser reads 'fn (u: f32) [ribs, var n = 0] f32 { ... }' and
 *   'x => x * 2' into a ClosureNode.
 * - Name resolution resolves the body in the code around it, with its own
 *   parameters and state names hooked over that, and notes each variable of the
 *   code around that the body names: the closure borrows it (closureNoteUse).
 * - Type check (closureTypeCheck) makes the hidden struct: a field for each
 *   state entry, a field holding a borrow for each variable the body names, and
 *   '()' holding the body. A name inside the body that names one of them is
 *   rewritten to the field's access when the body is checked (closureUse). The
 *   literal itself becomes 'Hidden(state values, &variables)'.
 *
 * Whether a borrow is '&' or '&mut', and whether '()' takes 'self: &' or 'self
 * &mut', is what the body does with it. It is found by trying: the body is
 * checked, its diagnostics unprinted, as a clone, with the weakest permissions;
 * if that fails it is checked with every borrow the variable allows '&mut', and
 * then each is taken back one at a time as long as the body still checks.
 *
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

FnSigNode *closureHint = NULL;
Name *closureMethod = NULL;
StructNode *closureTrait = NULL;
int closureInferring = 0;

// What a literal given where the trait 'trait' is wanted must be: the signature
// of the trait's one required method, without its receiver, and that method's
// name. NULL when the trait is not one a literal fills: '*count' says how many
// required methods and fields it has, and '*method' the name of the first
// required method. A method with a body is a default, which the literal's struct
// inherits as any implementer does (structInheritDefaults), and is not counted.
FnSigNode *closureTraitSig(StructNode *trait, Name **method, uint32_t *count) {
    *count = trait->fields.used;
    *method = NULL;
    FnDclNode *only = NULL;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&trait->nodelist, cnt, nodesp)) {
        // A private method counts too: a generic bound requires it (a reference to the
        // trait has no slot for it, which its own use says)
        if ((*nodesp)->tag != FnDclTag || !((*nodesp)->flags & FlagMethFld) || ((FnDclNode*)*nodesp)->value != NULL)
            continue;
        if (only == NULL)
            only = (FnDclNode*)*nodesp;
        ++*count;
    }
    if (only)
        *method = only->namesym;
    if (*count != 1 || only == NULL || only->genericinfo)
        return NULL;
    FnSigNode *msig = (FnSigNode*)itypeGetTypeDcl(only->vtype);
    if (msig->tag != FnSigTag || msig->parms->used == 0)
        return NULL;
    FnSigNode *sig = newFnSigNode();
    inodeLexCopy((INode*)sig, (INode*)only);
    for (uint32_t i = 1; i < msig->parms->used; ++i)
        nodesAdd(&sig->parms, nodesGet(msig->parms, i));
    sig->rettype = msig->rettype;
    return sig;
}

// Whether the method the closure struct holds takes 'self: &mut'
int closureMethodMutates(ClosureInfo *info) {
    INode *meth = info->method ? namespaceFind(&info->strct->namespace, info->method) : NULL;
    if (meth == NULL || meth->tag != FnDclTag)
        return 0;
    FnSigNode *sig = (FnSigNode*)itypeGetTypeDcl(((FnDclNode*)meth)->vtype);
    INode *selftype = sig->tag == FnSigTag && sig->parms->used ? iexpGetTypeDcl(nodesGet(sig->parms, 0)) : NULL;
    return selftype && selftype->tag == RefTag && itypeGetTypeDcl(((RefNode*)selftype)->perm) == (INode*)mutPerm;
}

ClosureNode *newClosureNode() {
    ClosureNode *node;
    newNode(node, ClosureNode, ClosureTag);
    node->vtype = unknownType;
    node->sig = newFnSigNode();
    node->state = newNodes(2);
    node->body = NULL;
    node->captures = newNodes(2);
    node->outerself = NULL;
    node->outer = NULL;
    node->outerscope = 0;
    node->isarrow = 0;
    node->gen = NULL;
    return node;
}

// The copy of a closure literal, name resolved and not yet checked. Its state
// entries, parameters and body are copied, and each variable it borrows is
// pointed at the copy of its declaration where that was copied too.
uint32_t closuresCloned = 0;

INode *cloneClosureNode(CloneState *cstate, ClosureNode *node) {
    ++closuresCloned;
    ClosureNode *newnode = memAllocBlk(sizeof(ClosureNode));
    memcpy(newnode, node, sizeof(ClosureNode));
    uint32_t dclpos = cloneDclPush();
    newnode->state = newNodes(node->state->used + 1);
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(node->state, cnt, nodesp))
        nodesAdd(&newnode->state, cloneNode(cstate, *nodesp));
    newnode->sig = (FnSigNode*)cloneNode(cstate, (INode*)node->sig);
    newnode->body = cloneNode(cstate, node->body);
    newnode->captures = newNodes(node->captures->used + 1);
    for (nodesFor(node->captures, cnt, nodesp))
        nodesAdd(&newnode->captures, cloneDclFix(*nodesp));
    if (node->outerself)
        newnode->outerself = (VarDclNode*)cloneDclFix((INode*)node->outerself);
    newnode->outer = NULL;
    if (node->gen) {
        ClosureGen *gen = (ClosureGen*)memAllocBlk(sizeof(ClosureGen));
        memcpy(gen, node->gen, sizeof(ClosureGen));
        if (gen->isa)
            gen->isa = cloneNode(cstate, gen->isa);
        gen->ytype = cloneNode(cstate, gen->ytype);
        gen->nonetype = cloneNode(cstate, gen->nonetype);
        gen->none = cloneNode(cstate, gen->none);
        if (gen->steptype)
            gen->steptype = cloneNode(cstate, gen->steptype);
        if (gen->etype)
            gen->etype = cloneNode(cstate, gen->etype);
        newnode->gen = gen;
    }
    cloneDclPop(dclpos);
    return (INode*)newnode;
}

void closurePrint(ClosureNode *node) {
    inodeFprint("fn");
    inodePrintNode((INode*)node->sig);
    if (node->state->used) {
        inodeFprint(" [");
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(node->state, cnt, nodesp)) {
            inodePrintNode(*nodesp);
            if (cnt > 1)
                inodeFprint(", ");
        }
        inodeFprint("]");
    }
    inodeFprint(" {} ");
    inodePrintNode(node->body);
}

uint32_t closureParmCount(ClosureNode *node) {
    return node->sig->parms->used;
}

int closureNeedsSig(ClosureNode *node) {
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(node->sig->parms, cnt, nodesp))
        if (((VarDclNode*)*nodesp)->vtype == unknownType)
            return 1;
    return 0;
}

// ---------------------------------------------------------------------------
// Name resolution

static int closureHas(Nodes *list, INode *node) {
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(list, cnt, nodesp))
        if (*nodesp == node)
            return 1;
    return 0;
}

// Is this variable the literal's own: a parameter, a state entry, or a local
// of its body? Anything else it can see is of the code around it.
static int closureOwns(ClosureNode *clo, VarDclNode *var) {
    return var->scope > clo->outerscope || closureHas(clo->sig->parms, (INode*)var)
        || closureHas(clo->state, (INode*)var);
}

void closureNameRes(NameResState *pstate, ClosureNode *node) {
    // The state's values and the parameters' types are read in the code around
    // the literal: the names the closure declares are not in scope in them
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(node->state, cnt, nodesp)) {
        VarDclNode *ent = (VarDclNode*)*nodesp;
        inodeNameRes(pstate, (INode**)&ent->perm);
        inodeNameRes(pstate, &ent->value);
    }
    inodeNameRes(pstate, (INode**)&node->sig);
    // So are a generator's types (parsegen.c)
    if (node->gen) {
        if (node->gen->isa)
            inodeNameRes(pstate, &node->gen->isa);
        inodeNameRes(pstate, &node->gen->ytype);
        inodeNameRes(pstate, &node->gen->nonetype);
        inodeNameRes(pstate, &node->gen->none);
        if (node->gen->steptype)
            inodeNameRes(pstate, &node->gen->steptype);
        if (node->gen->etype)
            inodeNameRes(pstate, &node->gen->etype);
    }

    // A closure's names must differ from each other
    INode **otherp;
    uint32_t othercnt;
    for (nodesFor(node->sig->parms, cnt, nodesp)) {
        for (otherp = nodesp + 1, othercnt = cnt - 1; othercnt; --othercnt, ++otherp)
            if (((VarDclNode*)*nodesp)->namesym == ((VarDclNode*)*otherp)->namesym)
                errorMsgNode(*otherp, ErrorDupName, "Name is already defined. Only one allowed.");
    }
    for (nodesFor(node->state, cnt, nodesp)) {
        for (otherp = nodesp + 1, othercnt = cnt - 1; othercnt; --othercnt, ++otherp)
            if (((VarDclNode*)*nodesp)->namesym == ((VarDclNode*)*otherp)->namesym)
                errorMsgNode(*otherp, ErrorDupName, "Name is already defined. Only one allowed.");
        for (otherp = &nodesGet(node->sig->parms, 0), othercnt = node->sig->parms->used; othercnt; --othercnt, ++otherp)
            if (((VarDclNode*)*nodesp)->namesym == ((VarDclNode*)*otherp)->namesym)
                errorMsgNode(*nodesp, ErrorDupName, "Name is already defined. Only one allowed.");
    }

    nametblHookPush();
    for (nodesFor(node->sig->parms, cnt, nodesp))
        nametblHookNode(((VarDclNode*)*nodesp)->namesym, *nodesp);
    for (nodesFor(node->state, cnt, nodesp))
        nametblHookNode(((VarDclNode*)*nodesp)->namesym, *nodesp);

    node->outer = pstate->closure;
    node->outerscope = pstate->scope;
    pstate->closure = node;
    BlockNode *svloop = pstate->loopblock;
    BlockNode *svouter = pstate->outerloop;
    pstate->loopblock = NULL;
    pstate->outerloop = NULL;
    inodeNameRes(pstate, &node->body);
    pstate->loopblock = svloop;
    pstate->outerloop = svouter;
    pstate->closure = node->outer;
    nametblHookPop();
}

// A name was bound inside a closure literal's body. A variable of the code
// around, or the 'self' a bare member name is reached through, is one the
// closure borrows.
void closureNoteUse(NameResState *pstate, NameUseNode *name) {
    ClosureNode *clo = pstate->closure;
    INode *dcl = name->dclnode;
    if (clo == NULL || dcl == NULL)
        return;
    VarDclNode *var = NULL;
    int member = 0;
    if (dcl->tag == VarDclTag)
        var = (VarDclNode*)dcl;
    else if (!(name->flags & FlagQualified) && inodeIsMember(dcl)) {
        INode *self = selfName->node;
        if (self && self->tag == VarDclTag) {
            var = (VarDclNode*)self;
            member = 1;
        }
    }
    // A global, and a function's static, are reached by name from anywhere
    if (var == NULL || var->scope == 0 || (var->flags & FlagStatic))
        return;
    for (ClosureNode *c = clo; c && !closureOwns(c, var); c = c->outer) {
        if (!closureHas(c->captures, (INode*)var))
            nodesAdd(&c->captures, (INode*)var);
        if (member)
            c->outerself = var;
    }
}

// ---------------------------------------------------------------------------
// The hidden struct

// One order a '()' might have to promise: 'longer' outlasts 'shorter'
typedef struct ClosureOrder {
    Name *longer;
    Name *shorter;
    uint8_t group;          // 0: a parameter is stored into a field; 1: one field's borrow into another; 2: the result comes from a field
    uint8_t on;             // Is it in the guess?
} ClosureOrder;

// What a guess at the permissions is: whether '()' takes 'self: &mut', and
// whether each variable the body names is borrowed '&mut'. And, where '()' is
// elided as written, a guess at what it orders
typedef struct ClosurePlan {
    uint8_t selfmut;
    uint8_t *capmut;
    Name *method;           // The name of the one method: '()', or the trait's method a literal fills
    StructNode *trait;      // The trait a literal fills, whose default methods the struct inherits; or NULL
    uint8_t elide;          // '()' is elided as written, and each field has lifetimes of its own
    Name **outer;           // Per field (state, then captures): the lifetime of its borrow, or NULL
    Name **inner;           // Per field: the lifetime of what a captured variable holds, or NULL
    ClosureOrder *orders;   // The orders '()' may promise
    uint32_t norders;
} ClosurePlan;

static uint32_t closureSerial = 0;

uint32_t closureSerialNow(void) {
    return closureSerial;
}

// Does this variable allow a '&mut' borrow of it?
static int closureVarMut(VarDclNode *var) {
    INode *perm = itypeGetTypeDcl(var->perm);
    return perm->tag == PermTag && (permGetFlags(perm) & MayWrite);
}

// The access of a closure's field from inside its '()': 'self.name'
static INode *closureFieldAccess(ClosureInfo *info, FieldDclNode *field, INode *lexnode) {
    NameUseNode *selfuse = newNameUseNode(selfName);
    inodeLexCopy((INode*)selfuse, lexnode);
    selfuse->dclnode = (INode*)info->selfparm;
    selfuse->vtype = info->selfparm->vtype;
    FnCallNode *access = newFnCallNode((INode*)selfuse, 0);
    inodeLexCopy((INode*)access, lexnode);
    NameUseNode *member = newMemberUseNode(field->namesym);
    inodeLexCopy((INode*)member, lexnode);
    access->methfld = (INode*)member;
    return (INode*)access;
}

int closureUse(TypeCheckState *pstate, NameUseNode **namep) {
    NameUseNode *name = *namep;
    FnDclNode *fn = pstate->fn;
    if (fn == NULL || fn->closure == NULL || name->dclnode == NULL || name->dclnode->tag != VarDclTag)
        return 0;
    ClosureInfo *info = fn->closure;
    for (uint32_t i = 0; i < info->ncaps; ++i) {
        ClosureCap *cap = &info->caps[i];
        if ((INode*)cap->dcl != name->dclnode)
            continue;
        INode *access = closureFieldAccess(info, cap->field, (INode*)name);
        *((INode**)namep) = access;
        inodeTypeCheckAny(pstate, (INode**)namep);
        // A borrowed variable is the place the borrow points at
        if (!cap->state && !inodeIsError(*(INode**)namep))
            derefInject((INode**)namep);
        return 1;
    }
    return 0;
}

ClosureInfo *closureOfStruct(INode *node) {
    if (node == NULL || node->tag != StructTag)
        return NULL;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&((StructNode*)node)->nodelist, cnt, nodesp))
        if ((*nodesp)->tag == FnDclTag && ((FnDclNode*)*nodesp)->closure)
            return ((FnDclNode*)*nodesp)->closure;
    return NULL;
}

ClosureInfo *closureOfDcl(INode *dcl) {
    return closureOfStruct(inodeGetOwner(dcl));
}

INode *closureSelfParm(FnDclNode *fn) {
    if (fn->closure)
        return (INode*)fn->closure->outerself;
    return nodesGet(((FnSigNode*)fn->vtype)->parms, 0);
}

// ---------------------------------------------------------------------------
// Closures in GPU code

// Why 'type' may not be held by a closure in GPU code, or NULL when it may. The
// closure is inlined into its kernel and dissolves there into locals, so what it
// holds must be what a GPU has: numbers, structs and arrays of them, and borrows
// of memory the GPU has (a local, a buffer's slice), which are as safe as the
// type they point at. A GPU has no allocator, so no owning reference; no code
// pointer, so no function reference and no virtual reference; and no address
// that means anything outside the kernel, so no raw pointer. 'depth' bounds the
// walk of a type that names itself.
static const char *closureGpuWhy(INode *type, int depth) {
    if (type == NULL || !isTypeNode(type) || depth > 8)
        return NULL;
    INode *dcl = itypeGetTypeDcl(type);
    switch (dcl->tag) {
    case ArrayTag:
        return closureGpuWhy(arrayElemType(dcl), depth + 1);
    case StructTag: {
        StructNode *strnode = (StructNode*)dcl;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            FieldDclNode *field = (FieldDclNode*)*nodesp;
            if (field->tag != FieldDclTag || field->namesym == NULL)
                continue;
            const char *why = closureGpuWhy(field->vtype, depth + 1);
            if (why)
                return why;
        }
        return NULL;
    }
    case RefTag:
    case ArrayRefTag: {
        RefNode *ref = (RefNode*)dcl;
        if (ref->vtexp && isTypeNode(ref->vtexp) && itypeGetTypeDcl(ref->vtexp)->tag == FnSigTag)
            return "a function reference, a pointer to code, which a GPU has none of";
        if (ref->region == NULL || itypeGetTypeDcl(ref->region) != borrowRef)
            return "an owning reference (Uni, Rc, Arc, Gc), which needs an allocator a GPU has none of";
        return closureGpuWhy(ref->vtexp, depth + 1);
    }
    case VirtRefTag:
        return "a virtual reference, which dispatches through a table of code pointers a GPU has none of";
    case PtrTag:
        return "a raw pointer, whose address means nothing on a GPU";
    default:
        return NULL;
    }
}

// Refuse a closure in GPU code that holds what a GPU has none of. Answers
// whether it holds only what a GPU has.
static int closureGpuCheck(ClosureNode *clo, INode **statetypes) {
    uint32_t k = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(clo->state, cnt, nodesp)) {
        VarDclNode *ent = (VarDclNode*)*nodesp;
        const char *why = closureGpuWhy(statetypes[k++], 0);
        if (why) {
            errorMsgNode((INode*)ent, ErrorGpuClosureData,
                "This closure, written in GPU code, holds %s as its own state, and its type %s is %s. In GPU code a closure holds numbers, structs and arrays of them, and borrows of memory the GPU has.",
                &ent->namesym->namestr, itypeName(statetypes[k - 1]), why);
            return 0;
        }
    }
    for (nodesFor(clo->captures, cnt, nodesp)) {
        VarDclNode *var = (VarDclNode*)*nodesp;
        const char *why = closureGpuWhy(var->vtype, 0);
        if (why) {
            errorMsgNode((INode*)clo, ErrorGpuClosureData,
                "This closure, written in GPU code, borrows %s, and its type %s is %s. In GPU code a closure holds numbers, structs and arrays of them, and borrows of memory the GPU has.",
                &var->namesym->namestr, itypeName(var->vtype), why);
            return 0;
        }
    }
    return 1;
}

// Whether 'from' is a reference to a closure's hidden struct, and 'totype' a
// virtual reference (a '&<Trait', or an owner of a trait): the closure would be
// called through a table of code pointers. Refused in GPU code, where the
// closure is taken by a generic bound by a signature and inlined.
int closureGpuVirtRefused(INode *from, INode *totypedcl) {
    if (!flowGpu || totypedcl->tag != VirtRefTag || !isExpNode(from))
        return 0;
    INode *fromtype = iexpGetTypeDcl(from);
    if (fromtype->tag != RefTag || closureOfStruct(itypeGetTypeDcl(((RefNode*)fromtype)->vtexp)) == NULL)
        return 0;
    errorMsgNode(from, ErrorGpuClosureRef,
        "A closure in GPU code cannot be made a virtual reference: it would be called through a table of code pointers, which a GPU has none of. Give it to a function generic over its signature, '[F: fn(...)]', which is inlined.");
    return 1;
}

// The name of the field holding what 'name' names: one no source spells, that
// reads as the author's. A field is the compiler's, so what a closure holds is
// read only through its '()', whose signature says what comes out of it (and no
// capture collides with a member, as a generator's 'next' and the Iterator
// defaults it has would)
static Name *closureFieldName(Name *name) {
    return nametblPrivate(&name->namestr, name->namesz);
}

// Give each field that holds a borrow lifetimes of its own, and name the orders
// '()' may have to promise among them and the unnamed one its author wrote. A
// closure holding more of them than a struct may declare is left as it was.
static void closureLifeNames(ClosureNode *clo, INode **statetypes, ClosurePlan *plan) {
    uint32_t nstate = clo->state->used;
    uint32_t nfield = nstate + clo->captures->used;
    plan->outer = memAllocBlk((nfield ? nfield : 1) * sizeof(Name*));
    plan->inner = memAllocBlk((nfield ? nfield : 1) * sizeof(Name*));
    Name *names[2 * LifeMaxSlots];
    uint32_t field[2 * LifeMaxSlots];
    uint32_t nnames = 0;
    for (uint32_t k = 0; k < nfield; ++k) {
        plan->outer[k] = plan->inner[k] = NULL;
        INode *type = k < nstate ? statetypes[k] : ((VarDclNode*)nodesGet(clo->captures, k - nstate))->vtype;
        int holds = itypeCarriesEndingBorrow(type);
        if (k < nstate && !holds)
            continue;
        if (nnames + 2 > LifeMaxSlots) {
            plan->elide = 0;
            return;
        }
        char buf[24];
        snprintf(buf, sizeof(buf), "'c%u", (unsigned)k);
        plan->outer[k] = names[nnames] = nametblFind(buf, strlen(buf));
        field[nnames++] = k;
        if (k >= nstate && holds) {
            snprintf(buf, sizeof(buf), "'c%ui", (unsigned)k);
            plan->inner[k] = names[nnames] = nametblFind(buf, strlen(buf));
            field[nnames++] = k;
        }
    }
    plan->orders = memAllocBlk((nnames * nnames + 2 * nnames + 1) * sizeof(ClosureOrder));
    for (uint32_t i = 0; i < nnames; ++i) {
        // NULL is the unnamed lifetime: what elision gives the parameters and
        // the result as they are written
        ClosureOrder *order = &plan->orders[plan->norders++];
        order->longer = NULL;
        order->shorter = names[i];
        order->group = 0;
        order = &plan->orders[plan->norders++];
        order->longer = names[i];
        order->shorter = NULL;
        order->group = 2;
        for (uint32_t j = 0; j < nnames; ++j) {
            if (field[i] == field[j])
                continue;
            order = &plan->orders[plan->norders++];
            order->longer = names[i];
            order->shorter = names[j];
            order->group = 1;
        }
    }
}

static void closureOrdersSet(ClosurePlan *plan, uint8_t on) {
    for (uint32_t i = 0; i < plan->norders; ++i)
        plan->orders[i].on = on;
}

// The hidden struct's lifetimes, one for each borrow its fields hold, and the
// field types written with them
static void closureLifeDeclare(ClosureNode *clo, StructNode *st, ClosurePlan *plan, ClosureInfo *info) {
    LifeParms *parms = newLifeParms();
    parms->order = newLifeOrder();
    for (uint32_t k = 0; k < info->ncaps; ++k) {
        if (plan->outer[k] == NULL)
            continue;
        FieldDclNode *fld = info->caps[k].field;
        lifeParmsDeclare(parms, plan->outer[k], (INode*)clo);
        if (info->caps[k].state) {
            fld->vtype = lifeRenamed(fld->vtype, plan->outer[k]);
            continue;
        }
        RefNode *ref = (RefNode*)fld->vtype;
        ref->lifename = plan->outer[k];
        if (plan->inner[k]) {
            lifeParmsDeclare(parms, plan->inner[k], (INode*)clo);
            lifeOrderAdd(parms->order, plan->inner[k], plan->outer[k], (INode*)clo);
            ref->vtexp = lifeRenamed(ref->vtexp, plan->inner[k]);
        }
    }
    if (parms->count == 0)
        return;
    st->lifeparms = parms;
    lifeStructDeclare(st);
}

// What a generator's struct has beside a closure's fields and its 'next', as a
// named generator's has (parsegen.c): the field saying where the body resumes,
// an empty 'final' its frame's drop hangs on, and a function giving the 'None'
// its end hands the caller. It declares what it is, and its generator record is
// made before it is checked, since checking asks of it
static void closureBuildGen(ClosureNode *clo, StructNode *st, FnDclNode *step) {
    ClosureGen *cg = clo->gen;
    INode *at = (INode*)clo;

    FieldDclNode *state = newFieldDclNode(nametblPrivate("state'", 6), (INode*)newPermUseNode(mutPerm));
    inodeLexCopy((INode*)state, at);
    state->vtype = (INode*)u32Type;
    state->flags |= FlagMethFld;
    state->index = (uint16_t)st->fields.used;
    structAddField(st, state);

    FnSigNode *finsig = newFnSigNode();
    inodeLexCopy((INode*)finsig, at);
    VarDclNode *self = newVarDclNode(selfName, VarDclTag, (INode*)immPerm);
    inodeLexCopy((INode*)self, at);
    self->vtype = (INode*)newRefNodeFull(RefTag, at, borrowRef,
        (INode*)newPermUseNode(uniPerm), newNameUseFromDclNode((INode*)st, at));
    self->scope = 1;
    self->index = 0;
    self->flowtempflags |= VarInitialized;
    nodesAdd(&finsig->parms, (INode*)self);
    finsig->rettype = (INode*)newVoidNode();
    inodeLexCopy(finsig->rettype, at);
    BlockNode *finbody = newBlockNode();
    inodeLexCopy((INode*)finbody, at);
    finbody->stmts = newNodes(2);
    FnDclNode *finfn = newFnDclNode(finalName, FlagMethFld, (INode*)finsig, (INode*)finbody);
    inodeLexCopy((INode*)finfn, at);
    iNsTypeAddFn((INsTypeNode*)st, finfn);

    FnSigNode *nonesig = newFnSigNode();
    inodeLexCopy((INode*)nonesig, at);
    nonesig->rettype = cg->nonetype;
    BlockNode *nonebody = newBlockNode();
    inodeLexCopy((INode*)nonebody, at);
    nonebody->stmts = newNodes(2);
    nodesAdd(&nonebody->stmts, cg->none);
    FnDclNode *nonefn = newFnDclNode(nametblPrivate("none'", 5), 0, (INode*)nonesig, (INode*)nonebody);
    inodeLexCopy((INode*)nonefn, at);
    iNsTypeAddFn((INsTypeNode*)st, nonefn);

    st->basetrait = cg->isa;
    // An async one's 'next' takes the wake, as a type declaring the trait does
    if (cg->isasync) {
        st->stepnext = 1;
        actorStepParmAdd(st, 1);
    }

    GenInfo *info = yieldGenNew(step, st, nonefn);
    info->twoway = cg->twoway;
    info->isasync = cg->isasync;
    info->state = state;
}

// Make the hidden struct for a literal under a guess at its permissions, and
// check it. 'statetypes' are the state entries' types, from their values.
// Answers the struct, whose '()' is checked by the time it returns unless a
// layout is in flight. 'final' puts it among the module's nodes, to be
// generated.
static StructNode *closureBuild(TypeCheckState *pstate, ClosureNode *clo, ClosurePlan *plan,
        INode **statetypes, FnSigNode *exsig, int final) {
    ModuleNode *mod = dclInfoGetModule((INode*)pstate->fn);
    char buf[48];
    snprintf(buf, sizeof(buf), "closure#%u", ++closureSerial);
    StructNode *st = newStructNode(nametblFind(buf, strlen(buf)));
    inodeLexCopy((INode*)st, (INode*)clo);
    dclInfoJoin((INode*)st, (INode*)mod);

    ClosureInfo *info = memAllocBlk(sizeof(ClosureInfo));
    info->strct = st;
    info->ncaps = clo->state->used + clo->captures->used;
    info->caps = memAllocBlk((info->ncaps ? info->ncaps : 1) * sizeof(ClosureCap));
    info->outerself = clo->outerself;
    info->retinfer = 0;
    info->retset = 0;
    info->method = plan->method;
    info->errbase = errorsOwn();
    info->serial = closureSerial;
    info->expanded = (pstate->fn->flags & FlagInline) || dclIsInstance((INode*)pstate->fn);
    info->lit = clo;
    info->within = pstate->fn;

    // The state entries are fields holding their values, then a field for each
    // variable of the code around that the body names, holding a borrow of it
    uint32_t k = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(clo->state, cnt, nodesp)) {
        VarDclNode *ent = (VarDclNode*)*nodesp;
        FieldDclNode *fld = newFieldDclNode(closureFieldName(ent->namesym), ent->perm);
        inodeLexCopy((INode*)fld, (INode*)ent);
        fld->vtype = statetypes[k];
        fld->flags |= FlagMethFld;
        fld->index = (uint16_t)k;
        structAddField(st, fld);
        info->caps[k].dcl = ent;
        info->caps[k].field = fld;
        info->caps[k].state = 1;
        ++k;
    }
    uint32_t ci = 0;
    for (nodesFor(clo->captures, cnt, nodesp)) {
        VarDclNode *var = (VarDclNode*)*nodesp;
        Name *fname = closureFieldName(var->namesym);
        FieldDclNode *fld = newFieldDclNode(fname, (INode*)newPermUseNode(immPerm));
        inodeLexCopy((INode*)fld, (INode*)clo);
        fld->vtype = (INode*)newRefNodeFull(RefTag, (INode*)clo, borrowRef,
            (INode*)newPermUseNode(plan->capmut[ci] ? mutPerm : roPerm), var->vtype);
        // The borrow of a variable, not of a value that holds references: a
        // '&mut' the variable holds is written through it (iexpReachWrites)
        ((RefNode*)fld->vtype)->capture = 1;
        fld->flags |= FlagMethFld;
        fld->index = (uint16_t)k;
        structAddField(st, fld);
        info->caps[k].dcl = var;
        info->caps[k].field = fld;
        info->caps[k].state = 0;
        ++k;
        ++ci;
    }

    // '()': the user's parameters after a 'self' of the struct, the body
    FnSigNode *sig = clo->sig;
    if (sig->rettype == unknownType) {
        if (exsig && exsig->rettype != unknownType)
            sig->rettype = lifeUnbounded(exsig->rettype);
        else {
            // Read off the paths when the body is checked (closureImplicitReturn)
            sig->rettype = (INode*)newVoidNode();
            inodeLexCopy(sig->rettype, (INode*)clo);
            info->retinfer = 1;
        }
    }
    if (plan->elide)
        closureLifeDeclare(clo, st, plan, info);
    VarDclNode *self = newVarDclNode(selfName, VarDclTag, (INode*)immPerm);
    inodeLexCopy((INode*)self, (INode*)clo);
    NameUseNode *selftype = (NameUseNode*)newNameUseFromDclNode((INode*)st, (INode*)clo);
    if (st->lifeparms) {
        LifeUse *lifeuse = memAllocBlk(sizeof(LifeUse));
        memset(lifeuse, 0, sizeof(LifeUse));
        lifeuse->names = st->lifeparms->names;
        lifeuse->count = st->lifeparms->count;
        lifeuse->at = (INode*)clo;
        selftype->lifeuse = lifeuse;
    }
    self->vtype = (INode*)newRefNodeFull(RefTag, (INode*)clo, borrowRef,
        (INode*)newPermUseNode(plan->selfmut ? mutPerm : roPerm), (INode*)selftype);
    // The author's signature is elided as they wrote it, and 'self', which they
    // did not write, has a lifetime of its own
    if (plan->elide)
        ((RefNode*)self->vtype)->lifename = nametblFind("'closure", 8);
    self->scope = 1;
    self->index = 0;
    self->flowtempflags |= VarInitialized;
    info->selfparm = self;
    nodesInsert(&sig->parms, (INode*)self, 0);
    if (plan->elide) {
        sig->lifenamed = 1;
        sig->lifeorder = newLifeOrder();
        for (uint32_t i = 0; i < plan->norders; ++i) {
            if (plan->orders[i].on)
                lifeOrderAdd(sig->lifeorder, plan->orders[i].longer, plan->orders[i].shorter, (INode*)clo);
        }
    }
    uint16_t parmnbr = 0;
    for (nodesFor(sig->parms, cnt, nodesp))
        ((VarDclNode*)*nodesp)->index = parmnbr++;
    FnDclNode *fn = newFnDclNode(plan->method, FlagMethFld | FlagPub, (INode*)sig, clo->body);
    inodeLexCopy((INode*)fn, (INode*)clo);
    fn->closure = info;
    iNsTypeAddFn((INsTypeNode*)st, fn);
    if (clo->gen)
        closureBuildGen(clo, st, fn);
    // The default methods of the trait it fills, which any implementer inherits.
    // Not when the body needs a 'self: &mut' the trait's method does not give: the
    // literal is refused for that (ErrorVtableSelf), and defaults that read through
    // the trait's 'self: &' would only add their own failures to it
    if (plan->trait) {
        INode *traitmeth = namespaceFind(&plan->trait->namespace, plan->method);
        INode *tperm = traitmeth && traitmeth->tag == FnDclTag ? fnSigSelfBorrowPerm((FnDclNode*)traitmeth) : NULL;
        int stronger = plan->selfmut && tperm && tperm->tag == PermTag && !(permGetFlags(tperm) & MayWrite);
        if (!stronger)
            structInheritDefaults(st, plan->trait);
    }

    // A closure built inside a trial (error.h) is the trial's copy's, made to be
    // checked and dropped: it does not join the module, so nothing generates it
    if (final && !errorSilent)
        nodesAdd(&mod->nodes, (INode*)st);
    INode *stnode = (INode*)st;
    inodeTypeCheckAny(pstate, &stnode);
    return st;
}

// A plain function given where a callable owner is made: the reference to it is held
// by a struct of the compiler's, whose '()' calls it, so that an owner of the struct
// is the owner of a callable as any closure's is. The struct holds the one field,
// the reference, and its '()' takes the signature's parameters after a 'self: &'.
// Answers the struct, laid out; the caller makes a value of it from the reference.
StructNode *closureFnHolder(TypeCheckState *pstate, FnSigNode *sig, INode *reftype, INode *lexnode) {
    ModuleNode *mod = dclInfoGetModule((INode*)pstate->fn);
    char buf[48];
    snprintf(buf, sizeof(buf), "closure#%u", ++closureSerial);
    StructNode *st = newStructNode(nametblFind(buf, strlen(buf)));
    inodeLexCopy((INode*)st, lexnode);
    dclInfoJoin((INode*)st, (INode*)mod);

    ClosureInfo *info = memAllocBlk(sizeof(ClosureInfo));
    info->strct = st;
    info->caps = memAllocBlk(sizeof(ClosureCap));
    info->ncaps = 0;
    info->outerself = NULL;
    info->retinfer = 0;
    info->retset = 0;
    info->method = parensName;
    info->errbase = errorsOwn();
    info->serial = closureSerial;
    info->expanded = (pstate->fn->flags & FlagInline) || dclIsInstance((INode*)pstate->fn);
    info->lit = NULL;
    info->within = pstate->fn;

    FieldDclNode *fld = newFieldDclNode(nametblFind("f", 1), (INode*)newPermUseNode(immPerm));
    inodeLexCopy((INode*)fld, lexnode);
    fld->vtype = reftype;
    fld->flags |= FlagMethFld;
    fld->index = 0;
    structAddField(st, fld);

    FnSigNode *msig = newFnSigNode();
    inodeLexCopy((INode*)msig, lexnode);
    VarDclNode *self = newVarDclNode(selfName, VarDclTag, (INode*)immPerm);
    inodeLexCopy((INode*)self, lexnode);
    self->vtype = (INode*)newRefNodeFull(RefTag, lexnode, borrowRef,
        (INode*)newPermUseNode(roPerm), newNameUseFromDclNode((INode*)st, lexnode));
    self->scope = 1;
    self->index = 0;
    self->flowtempflags |= VarInitialized;
    info->selfparm = self;
    nodesAdd(&msig->parms, (INode*)self);
    FnCallNode *call = newFnCallNode(closureFieldAccess(info, fld, lexnode), sig->parms->used);
    inodeLexCopy((INode*)call, lexnode);
    INode **nodesp;
    uint32_t cnt;
    uint16_t parmnbr = 1;
    for (nodesFor(sig->parms, cnt, nodesp)) {
        VarDclNode *orig = (VarDclNode*)*nodesp;
        char pname[16];
        snprintf(pname, sizeof(pname), "a%u", (unsigned)parmnbr);
        VarDclNode *parm = newVarDclNode(nametblFind(pname, strlen(pname)), VarDclTag, orig->perm);
        inodeLexCopy((INode*)parm, lexnode);
        parm->vtype = orig->vtype;
        parm->scope = 1;
        parm->index = parmnbr++;
        parm->flowtempflags |= VarInitialized;
        nodesAdd(&msig->parms, (INode*)parm);
        NameUseNode *use = newNameUseNode(parm->namesym);
        inodeLexCopy((INode*)use, lexnode);
        use->dclnode = (INode*)parm;
        use->vtype = parm->vtype;
        nodesAdd(&call->args, (INode*)use);
    }
    msig->rettype = sig->rettype;
    BlockNode *body = newBlockNode();
    inodeLexCopy((INode*)body, lexnode);
    body->stmts = newNodes(2);
    nodesAdd(&body->stmts, (INode*)call);
    FnDclNode *fn = newFnDclNode(parensName, FlagMethFld | FlagPub, (INode*)msig, (INode*)body);
    inodeLexCopy((INode*)fn, lexnode);
    fn->closure = info;
    iNsTypeAddFn((INsTypeNode*)st, fn);

    // Made inside a trial, it is the trial's copy's (closureBuild)
    if (!errorSilent)
        nodesAdd(&mod->nodes, (INode*)st);
    INode *stnode = (INode*)st;
    inodeTypeCheckAny(pstate, &stnode);
    return st;
}

// Does this field's lifetime 'name' outlast anything its own field does not
// say: the result, a parameter's borrow or another field's? Only then may what
// it lends come out of the closure by a call
static int closureNameGiven(ClosurePlan *plan, uint32_t field, Name *name) {
    for (uint32_t i = 0; i < plan->norders; ++i) {
        ClosureOrder *order = &plan->orders[i];
        // (NULL is the unnamed lifetime, the written parameters' and result's)
        if (order->on && order->longer == name && (order->shorter == NULL
                || (order->shorter != plan->outer[field] && order->shorter != plan->inner[field])))
            return 1;
    }
    return 0;
}

// Mark each field nothing of which the '()' gives out (flowloan.h, LoanBlind):
// its signature says so, and its body is held to it
static void closureCapsBlind(StructNode *st, ClosurePlan *plan) {
    ClosureInfo *info = closureOfStruct((INode*)st);
    for (uint32_t k = 0; k < info->ncaps; ++k) {
        if (plan->outer[k] == NULL)
            continue;
        uint8_t given = closureNameGiven(plan, k, plan->outer[k]);
        uint8_t innergiven = plan->inner[k] && closureNameGiven(plan, k, plan->inner[k]);
        // What the captured variable holds comes out with a borrow of it
        uint8_t blind = 0;
        if (!given)
            blind |= CapBlindNear;
        if (!given && !innergiven)
            blind |= CapBlindFar;
        info->caps[k].field->capblind = blind;
    }
}

static int closureTrialMentions(INode *type, int depth);

// Does the closure, under this guess, check? Tried on a copy of the literal,
// its diagnostics unprinted and uncounted. 'rettype', where given, is set to the
// result type the trial's body gave, if it is one that outlives the trial
static int closureTry(TypeCheckState *pstate, ClosureNode *tmpl, ClosurePlan *plan, INode **statetypes,
        FnSigNode *exsig, INode **rettype) {
    ErrorTrial trial;
    errorTrialBegin(&trial, closureSerial);
    CloneState cstate;
    uint32_t dclpos = cloneDclPush();
    clonePushState(&cstate, NULL, NULL, pstate->scope, NULL, NULL);
    ClosureNode *copy = (ClosureNode*)cloneNode(&cstate, (INode*)tmpl);
    clonePopState();
    cloneDclPop(dclpos);
    closureBuild(pstate, copy, plan, statetypes, exsig, 0);
    if (rettype && !closureTrialMentions(copy->sig->rettype, 0))
        *rettype = copy->sig->rettype;
    int ok = errorTrialEnd(&trial);
    genericTrialPurge();
    return ok;
}

// What the elided '()' has to order, as few orders as its body checks with:
// none if that will do, else all of them less each the body does without,
// a group at a time and then one at a time. Where the body fails with all of
// them the failure is its own, and the real build reports it
static void closureOrderFind(TypeCheckState *pstate, ClosureNode *tmpl, ClosurePlan *plan,
        INode **statetypes, FnSigNode *exsig) {
    closureOrdersSet(plan, 0);
    if (closureTry(pstate, tmpl, plan, statetypes, exsig, NULL))
        return;
    closureOrdersSet(plan, 1);
    if (!closureTry(pstate, tmpl, plan, statetypes, exsig, NULL))
        return;
    for (uint8_t group = 0; group < 3; ++group) {
        uint32_t i, n = 0;
        for (i = 0; i < plan->norders; ++i) {
            if (plan->orders[i].group == group) {
                plan->orders[i].on = 0;
                ++n;
            }
        }
        if (n && !closureTry(pstate, tmpl, plan, statetypes, exsig, NULL)) {
            for (i = 0; i < plan->norders; ++i) {
                if (plan->orders[i].group == group)
                    plan->orders[i].on = 1;
            }
        }
    }
    for (uint8_t group = 0; group < 3; ++group) {
        for (uint32_t i = 0; i < plan->norders; ++i) {
            if (plan->orders[i].group != group || !plan->orders[i].on)
                continue;
            plan->orders[i].on = 0;
            if (!closureTry(pstate, tmpl, plan, statetypes, exsig, NULL))
                plan->orders[i].on = 1;
        }
    }
}

// Does this type name a closure's hidden struct made since the trial began, or
// an instance of a generic made with one?
static int closureTrialMentions(INode *type, int depth) {
    if (type == NULL || depth > 6 || !isTypeNode(type) || inodeIsError(type))
        return 0;
    INode *dcl = itypeGetDerefTypeDcl(type);
    if (dcl == NULL)
        return 0;
    ClosureInfo *info = closureOfStruct(dcl);
    if (info)
        return info->serial > errorTrialMark;
    Nodes *targs = itypeInstanceTypeArgs(dcl);
    if (targs == NULL)
        return 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(targs, cnt, nodesp))
        if (closureTrialMentions(*nodesp, depth + 1))
            return 1;
    return 0;
}

// Is this declaration made by a trial now open, so that it is the trial's and
// not the program's? A trial makes hidden structs for the copy it checks (and
// for closures written inside the copy), and a generic's instance made for one.
// Anything else it reaches first exists without it, is checked only once, and
// reports for the program (error.h, "A trial").
int closureTrialOwns(INode *dcl) {
    for (INode *node = dcl; node; node = inodeGetOwner(node)) {
        if (node->tag == FnDclTag) {
            FnDclNode *fn = (FnDclNode*)node;
            if (fn->namesym == NULL || (fn->closure && fn->closure->serial > errorTrialMark))
                return 1;
        }
        if (node->tag == StructTag) {
            ClosureInfo *info = closureOfStruct(node);
            if (info && info->serial > errorTrialMark)
                return 1;
        }
        Nodes *targs = itypeInstanceTypeArgs(node);
        if (targs) {
            INode **nodesp;
            uint32_t cnt;
            for (nodesFor(targs, cnt, nodesp))
                if (closureTrialMentions(*nodesp, 0))
                    return 1;
        }
    }
    return 0;
}

int closureTrialType(INode *type) {
    return errorSilent && closureTrialMentions(type, 0);
}

int closureTrialArgs(Nodes *args) {
    if (!errorSilent || args == NULL)
        return 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(args, cnt, nodesp))
        if (closureTrialMentions(*nodesp, 0))
            return 1;
    return 0;
}

// ---------------------------------------------------------------------------
// The signature a closure is given to

// The signature the position a closure is written in expects, or NULL; '*isref'
// is set where it is a function reference's, '&fn(...)'
static FnSigNode *closureExpectedSig(INode *expected, int *isref) {
    *isref = 0;
    if (closureHint) {
        FnSigNode *hint = closureHint;
        closureHint = NULL;
        return hint;
    }
    if (expected == NULL || expected == unknownType || expected == noCareType || !isTypeNode(expected))
        return NULL;
    INode *dcl = itypeGetTypeDcl(expected);
    if (dcl->tag == RefTag) {
        INode *target = itypeGetTypeDcl(((RefNode*)dcl)->vtexp);
        if (target->tag == FnSigTag) {
            *isref = 1;
            return (FnSigNode*)target;
        }
        return NULL;
    }
    return dcl->tag == FnSigTag ? (FnSigNode*)dcl : NULL;
}

// ---------------------------------------------------------------------------
// Type check

void closureTypeCheck(TypeCheckState *pstate, ClosureNode **nodep, INode *expected) {
    ClosureNode *clo = *nodep;
    INode **nodesp;
    uint32_t cnt;
    if (pstate->fn == NULL) {
        errorMsgNode((INode*)clo, ErrorClosureForm,
            "A closure is written inside a function: it borrows the variables around it and holds state, neither of which a global has.");
        *nodep = (ClosureNode*)newErrorNode((INode*)clo);
        return;
    }
    int isref;
    // The method of a trait this literal fills, when it was given where one is wanted
    Name *method = closureHint ? closureMethod : NULL;
    StructNode *filltrait = closureHint ? closureTrait : NULL;
    closureMethod = NULL;
    closureTrait = NULL;
    FnSigNode *exsig = closureExpectedSig(expected, &isref);
    // A generator closure's signature is its own, 'next''s: it takes none from where it is
    // given. A trait wanted there is for the coercion of its struct to meet; a signature
    // is nothing it can be
    if (clo->gen) {
        if (isref || (exsig && filltrait == NULL)) {
            errorMsgNode((INode*)clo, ErrorClosureForm,
                "This closure is written with 'yields', so it is an iterator, walked and stepped with 'next', and cannot be called: it is not given where a callable is wanted.");
            *nodep = (ClosureNode*)newErrorNode((INode*)clo);
            return;
        }
        exsig = NULL;
        method = NULL;
        filltrait = NULL;
        // A step's input and a yielded value that hold a borrow are refused: each input is
        // kept past the call that lent it, and the struct declares no lifetime to tie a
        // yielded borrow to
        if (clo->gen->steptype && itypeTypeCheck(pstate, &clo->gen->steptype)
            && itypeCarriesBorrow(clo->gen->steptype)) {
            errorMsgNode((INode*)clo, ErrorGenForm,
                "A two-way generator's step parameter cannot hold a borrow: the generator keeps each input across its 'yield's, past the call of 'next' that lent it. Pass a value it owns.");
            *nodep = (ClosureNode*)newErrorNode((INode*)clo);
            return;
        }
        if ((itypeTypeCheck(pstate, &clo->gen->ytype) && itypeCarriesBorrow(clo->gen->ytype))
            || (clo->gen->etype && itypeTypeCheck(pstate, &clo->gen->etype) && itypeCarriesBorrow(clo->gen->etype))) {
            errorMsgNode((INode*)clo, ErrorGenForm,
                "A generator closure cannot yet yield a value holding a borrow: its struct declares no lifetime to say what the borrow is of. Yield a value it owns, or declare a named generator, 'fn walk(t: &T) yields &U'.");
            *nodep = (ClosureNode*)newErrorNode((INode*)clo);
            return;
        }
    }
    char methtext[300] = "";
    if (method && method != parensName)
        snprintf(methtext, sizeof(methtext), "the trait's `%s`", &method->namestr);

    // The parameters take their types from the signature wanted where they are not written
    if (exsig && exsig->parms->used != clo->sig->parms->used) {
        errorMsgNode((INode*)clo, ErrorClosureParm,
            "This closure takes %u parameter%s, and %s takes %u.",
            clo->sig->parms->used, clo->sig->parms->used == 1 ? "" : "s",
            methtext[0] ? methtext : "the signature it is given to", exsig->parms->used);
        *nodep = (ClosureNode*)newErrorNode((INode*)clo);
        return;
    }
    uint32_t pi = 0;
    for (nodesFor(clo->sig->parms, cnt, nodesp)) {
        VarDclNode *parm = (VarDclNode*)*nodesp;
        // A type written for a trait's method is the method's, exactly
        if (parm->vtype != unknownType && methtext[0] && exsig
            && !itypeIsSame(parm->vtype, ((VarDclNode*)nodesGet(exsig->parms, pi))->vtype)) {
            errorMsgNode((INode*)parm, ErrorClosureParm,
                "%s takes %s there, and this closure writes another type for %s.",
                methtext, itypeName(((VarDclNode*)nodesGet(exsig->parms, pi))->vtype), &parm->namesym->namestr);
            *nodep = (ClosureNode*)newErrorNode((INode*)clo);
            return;
        }
        if (parm->vtype == unknownType) {
            if (exsig)
                parm->vtype = lifeUnbounded(((VarDclNode*)nodesGet(exsig->parms, pi))->vtype);
            else {
                errorMsgNode((INode*)parm, ErrorClosureParm,
                    "The type of %s is not written, and nothing here says what it is. Write it, as in 'fn (%s: i32) { ... }', or give the closure to a parameter whose signature does.",
                    &parm->namesym->namestr, &parm->namesym->namestr);
                *nodep = (ClosureNode*)newErrorNode((INode*)clo);
                return;
            }
        }
        ++pi;
    }
    if (methtext[0] && exsig && clo->sig->rettype != unknownType && !itypeIsSame(clo->sig->rettype, exsig->rettype)) {
        errorMsgNode((INode*)clo, ErrorClosureParm,
            "%s returns %s, and this closure is written to return another type.", methtext, itypeName(exsig->rettype));
        *nodep = (ClosureNode*)newErrorNode((INode*)clo);
        return;
    }

    // On a GPU a function reference is a pointer to code, which it has none of;
    // the closure is taken by a generic bound by its signature instead
    if (isref && flowGpu) {
        errorMsgNode((INode*)clo, ErrorGpuClosureRef,
            "A closure in GPU code cannot be made a function reference, '&fn(...)': a GPU has no pointers to code. Give it to a function generic over its signature, '[F: fn(...)]', which is inlined.");
        *nodep = (ClosureNode*)newErrorNode((INode*)clo);
        return;
    }

    // A closure that holds or borrows something is not a function
    if (isref && (clo->state->used || clo->captures->used)) {
        if (clo->captures->used)
            errorMsgNode((INode*)clo, ErrorClosureForm,
                "This closure borrows %s, so it is not a function and cannot be given where a function reference, '&fn(...)', is wanted: only a closure that holds and borrows nothing is one.",
                &((VarDclNode*)nodesGet(clo->captures, 0))->namesym->namestr);
        else
            errorMsgNode((INode*)clo, ErrorClosureForm,
                "This closure holds state of its own, so it is not a function and cannot be given where a function reference, '&fn(...)', is wanted: only a closure that holds and borrows nothing is one.");
        *nodep = (ClosureNode*)newErrorNode((INode*)clo);
        return;
    }

    // A closure that holds and borrows nothing is a function. Given where a
    // function reference is wanted, it is one.
    if (isref) {
        ModuleNode *mod = dclInfoGetModule((INode*)pstate->fn);
        FnSigNode *sig = clo->sig;
        if (sig->rettype == unknownType)
            sig->rettype = exsig->rettype;
        FnDclNode *fn = newFnDclNode(NULL, 0, (INode*)sig, clo->body);
        inodeLexCopy((INode*)fn, (INode*)clo);
        // Made inside a trial, it is the trial's copy's (closureBuild)
        if (!errorSilent)
            nodesAdd(&mod->nodes, (INode*)fn);
        dclInfoJoin((INode*)fn, (INode*)mod);
        INode *fnnode = (INode*)fn;
        inodeTypeCheckAny(pstate, &fnnode);
        NameUseNode *use = newNameUseNode(anonName);
        inodeLexCopy((INode*)use, (INode*)clo);
        use->dclnode = (INode*)fn;
        use->vtype = fn->vtype;
        RefNode *ref = newRefNodeFull(BorrowTag, (INode*)clo, borrowRef, unknownType, (INode*)use);
        INode *refnode = (INode*)ref;
        inodeTypeCheckAny(pstate, &refnode);
        *((INode**)nodep) = refnode;
        return;
    }

    // The state's values are checked where the closure is made, and give the
    // types of its fields. A copy of the literal as it stands is kept to try.
    ClosureNode *tmpl;
    {
        CloneState cstate;
        uint32_t dclpos = cloneDclPush();
        clonePushState(&cstate, NULL, NULL, pstate->scope, NULL, NULL);
        tmpl = (ClosureNode*)cloneNode(&cstate, (INode*)clo);
        clonePopState();
        cloneDclPop(dclpos);
    }
    INode **statetypes = memAllocBlk((clo->state->used ? clo->state->used : 1) * sizeof(INode*));
    uint32_t k = 0;
    for (nodesFor(clo->state, cnt, nodesp)) {
        VarDclNode *ent = (VarDclNode*)*nodesp;
        if (!iexpTypeCheckCoerce(pstate, unknownType, &ent->value) || !isExpNode(ent->value) || inodeIsError(ent->value)) {
            *nodep = (ClosureNode*)newErrorNode((INode*)clo);
            return;
        }
        statetypes[k++] = ((IExpNode*)ent->value)->vtype;
    }
    for (nodesFor(clo->captures, cnt, nodesp)) {
        VarDclNode *var = (VarDclNode*)*nodesp;
        if (var->vtype == unknownType) {
            errorMsgNode((INode*)clo, ErrorClosureForm,
                "The closure names %s, whose type is not known at this point.", &var->namesym->namestr);
            *nodep = (ClosureNode*)newErrorNode((INode*)clo);
            return;
        }
    }

    // In GPU code a closure holds only what a GPU has. Refused here, and built
    // all the same: the closure's value is one the rest of the call can use
    if (flowGpu)
        closureGpuCheck(clo, statetypes);

    // What the body does with what it names decides the permissions
    uint32_t ncap = clo->captures->used;
    ClosurePlan plan;
    plan.method = clo->gen ? nextName : method ? method : parensName;
    plan.trait = method ? filltrait : NULL;
    // A generator's 'next' moves its own state on, so it is always 'self: &mut'
    plan.selfmut = clo->gen != NULL;
    plan.capmut = memAllocBlk((ncap ? ncap : 1) * sizeof(uint8_t));
    memset(plan.capmut, 0, ncap ? ncap : 1);
    plan.elide = 0;
    plan.outer = plan.inner = NULL;
    plan.orders = NULL;
    plan.norders = 0;

    // Whether '()' is elided as written is asked of its signature, so a result
    // type read off the body is found first, by a trial that borrows all it may
    FnSigNode *sig = clo->sig;
    // What a written type borrows is read only once it is made: a generic
    // instance's, 'Option[&i64]', is a call until it is checked
    for (nodesFor(sig->parms, cnt, nodesp))
        itypeTypeCheck(pstate, &((VarDclNode*)*nodesp)->vtype);
    if (sig->rettype != unknownType)
        itypeTypeCheck(pstate, &sig->rettype);
    INode *rettype = sig->rettype != unknownType ? sig->rettype
        : exsig && exsig->rettype != unknownType ? lifeUnbounded(exsig->rettype) : unknownType;
    if (!clo->gen && rettype == unknownType) {
        int borrows = 0;
        for (nodesFor(sig->parms, cnt, nodesp))
            borrows |= itypeCarriesEndingBorrow(((IExpNode*)*nodesp)->vtype);
        if (borrows) {
            plan.selfmut = 1;
            uint32_t i = 0;
            for (nodesFor(clo->captures, cnt, nodesp))
                plan.capmut[i++] = (uint8_t)closureVarMut((VarDclNode*)*nodesp);
            INode *found = unknownType;
            closureTry(pstate, tmpl, &plan, statetypes, exsig, &found);
            if (lifeSigElides(sig, found)) {
                rettype = lifeErased(found);
                sig->rettype = tmpl->sig->rettype = rettype;
            }
            plan.selfmut = 0;
            memset(plan.capmut, 0, ncap ? ncap : 1);
        }
    }
    plan.elide = !clo->gen && lifeSigElides(sig, rettype);
    if (plan.elide) {
        closureLifeNames(clo, statetypes, &plan);
        // The permissions are tried with every order, so that no lifetime is
        // refused and taken for a permission's refusal
        closureOrdersSet(&plan, 1);
    }

    if (!closureTry(pstate, tmpl, &plan, statetypes, exsig, NULL)) {
        // The most any borrow allows; if the body fails with it, the failure is its own
        plan.selfmut = 1;
        uint32_t i = 0;
        for (nodesFor(clo->captures, cnt, nodesp))
            plan.capmut[i++] = (uint8_t)closureVarMut((VarDclNode*)*nodesp);
        if (closureTry(pstate, tmpl, &plan, statetypes, exsig, NULL)) {
            // Take back each borrow the body does not need
            for (i = 0; i < ncap; ++i) {
                if (!plan.capmut[i])
                    continue;
                plan.capmut[i] = 0;
                if (!closureTry(pstate, tmpl, &plan, statetypes, exsig, NULL))
                    plan.capmut[i] = 1;
            }
            int anymut = 0;
            for (i = 0; i < ncap; ++i)
                anymut |= plan.capmut[i];
            if (!anymut && !clo->gen) {
                plan.selfmut = 0;
                if (!closureTry(pstate, tmpl, &plan, statetypes, exsig, NULL))
                    plan.selfmut = 1;
            }
        }
    }
    if (plan.elide)
        closureOrderFind(pstate, tmpl, &plan, statetypes, exsig);

    int errorsBefore = errors;
    StructNode *st = closureBuild(pstate, clo, &plan, statetypes, exsig, 1);
    if (plan.elide)
        closureCapsBlind(st, &plan);
    // A closure whose body is refused has no value: what uses it is not judged
    if (errors != errorsBefore) {
        *nodep = (ClosureNode*)newErrorNode((INode*)clo);
        return;
    }

    // The literal is the construction of the struct: its state's values, and a
    // borrow of each variable the body names
    FnCallNode *call = newFnCallNode(newNameUseFromDclNode((INode*)st, (INode*)clo), clo->state->used + ncap);
    inodeLexCopy((INode*)call, (INode*)clo);
    call->flags |= FlagNew;
    if (call->args == NULL)
        call->args = newNodes(1);
    for (nodesFor(clo->state, cnt, nodesp))
        nodesAdd(&call->args, ((VarDclNode*)*nodesp)->value);
    uint32_t i = 0;
    for (nodesFor(clo->captures, cnt, nodesp)) {
        VarDclNode *var = (VarDclNode*)*nodesp;
        NameUseNode *use = newNameUseNode(var->namesym);
        inodeLexCopy((INode*)use, (INode*)clo);
        use->dclnode = (INode*)var;
        INode *borrow = (INode*)newRefNodeFull(BorrowTag, (INode*)clo, borrowRef,
            (INode*)newPermUseNode(plan.capmut[i++] ? mutPerm : roPerm), (INode*)use);
        ((RefNode*)borrow)->capture = 1;
        inodeTypeCheck(pstate, &borrow, unknownType);
        nodesAdd(&call->args, borrow);
    }
    // A generator is made unstarted (closureBuildGen's 'state')
    if (clo->gen) {
        ULitNode *start = newULitNodeTC(0, (INode*)u32Type);
        inodeLexCopy((INode*)start, (INode*)clo);
        nodesAdd(&call->args, (INode*)start);
    }
    INode *callnode = (INode*)call;
    typeLitNewClosure(pstate, (FnCallNode**)&callnode);
    *((INode**)nodep) = callnode;
}

// ---------------------------------------------------------------------------
// Reading the return type off the paths

// A statement that changes something, as the last of a closure's body, is the
// change and not a value to hand back: 'total += x;', 'n++;', 'a = b;', 'a <-> b;'
static int closureIsChange(INode *stmt) {
    return stmt->tag == AssignTag || stmt->tag == SwapTag
        || (stmt->tag == FnCallTag && (stmt->flags & FlagLvalOp));
}

// What the last line of an inferring closure gives, by its own paths, when it is or ends in
// an 'if' with no final 'else'. A path gives a value when its last line is an expression
// with no ';'. '*elseless' is set when an 'if' with no 'else' was met. Returns 1 if any
// path gives a value.
static int closureTailGivesValue(INode *stmt, int *elseless);

static int closureBlockGivesValue(BlockNode *blk, int *elseless) {
    if (blk->stmts == NULL || blk->stmts->used == 0)
        return 0;
    INode *last = nodesLast(blk->stmts);
    if (last->tag == ReturnTag || (blk->flags & FlagTailSemi))
        return 0;
    return closureTailGivesValue(last, elseless);
}

static int closureTailGivesValue(INode *stmt, int *elseless) {
    if (stmt->tag == BlockTag && !(((BlockNode*)stmt)->flags & FlagLoop))
        return closureBlockGivesValue((BlockNode*)stmt, elseless);
    if (stmt->tag == IfTag) {
        IfNode *ifnode = (IfNode*)stmt;
        int hasElse = (ifnode->flags & (FlagIfMatch | FlagIfMatchTail)) != 0;
        int value = 0;
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(ifnode->condblk, cnt, nodesp)) {
            if (*nodesp == elseCond)
                hasElse = 1;
            cnt--; nodesp++;
            if ((*nodesp)->tag == BlockTag && closureBlockGivesValue((BlockNode*)*nodesp, elseless))
                value = 1;
        }
        if (!hasElse)
            *elseless = 1;
        return value;
    }
    return isExpOrMacroNode(stmt) && !closureIsChange(stmt);
}

void closureImplicitReturn(FnDclNode *fn) {
    BlockNode *blk = (BlockNode*)fn->value;
    FnSigNode *sig = (FnSigNode*)fn->vtype;
    INode *last = blk->stmts->used ? nodesLast(blk->stmts) : NULL;
    if (last && last->tag == ReturnTag)
        return;
    // A last line ended by ';' throws its value away, so the closure returns nothing;
    // one without the ';' returns it. Either is the closure's to write, as its return
    // type is read off the paths
    int semi = (blk->flags & FlagTailSemi) != 0;
    // A last line that is, or ends in, an 'if' with no 'else' gives a value only on the paths
    // whose last line gives one. If none does, the line is nothing-valued and the closure
    // returns nothing. If some do, it is refused, as a function refuses it
    if (last && !semi && (last->tag == IfTag || last->tag == BlockTag)) {
        int elseless = 0;
        int value = closureTailGivesValue(last, &elseless);
        if (elseless) {
            if (value)
                errorMsgNode(last, ErrorTailOpen, "this 'if' gives a value on one path and nothing on the other: add an 'else', or end the line with ';' if the closure returns nothing");
            semi = 1;
        }
    }
    if (last && isExpOrMacroNode(last) && !closureIsChange(last) && !semi) {
        nodesLast(blk->stmts) = (INode*)newReturnNodeExp(last);
        return;
    }
    // Nothing to hand back: it returns nothing
    fn->closure->retset = 1;
    fnImplicitReturn(sig->rettype, blk);
}

// A closure whose return type is not written takes it from where it is given, and the
// ';' of its last line goes by that: left off where a value is wanted, kept where none is.
// (A closure that writes its type is judged as a function is, by the parser.)
void closureContextTail(FnDclNode *fn) {
    BlockNode *blk = (BlockNode*)fn->value;
    FnSigNode *sig = (FnSigNode*)fn->vtype;
    if (sig->retwritten || blk->stmts->used == 0)
        return;
    int voidret = sig->rettype->tag == VoidTag;
    if ((blk->flags & FlagTailSemi) && !voidret)
        errorMsgNode(blk->tailmark, ErrorTailSemi, TailSemiMsg);
    else if ((blk->flags & FlagTailOpen) && voidret)
        errorMsgNode(blk->tailmark, ErrorTailOpen, TailOpenMsg);
    // A last line that is, or ends in, an 'if' with no 'else' where no value is wanted: some
    // path giving a value is refused, as for an inferring closure
    else if (voidret && !(blk->flags & FlagTailSemi)) {
        INode *last = nodesLast(blk->stmts);
        if (last->tag == IfTag || last->tag == BlockTag) {
            int elseless = 0;
            if (closureTailGivesValue(last, &elseless) && elseless)
                errorMsgNode(last, ErrorTailOpen, "this 'if' gives a value on one path and nothing on the other: add an 'else', or end the line with ';' if the closure returns nothing");
        }
    }
}

void closureReturnTypeCheck(TypeCheckState *tstate, BreakRetNode *retnode) {
    FnDclNode *fn = tstate->fn;
    FnSigNode *sig = (FnSigNode*)fn->vtype;
    ClosureInfo *info = fn->closure;
    if (!info->retset) {
        info->retset = 1;
        closureInferring = 1;
        int typed = iexpTypeCheckCoerce(tstate, unknownType, &retnode->exp);
        closureInferring = 0;
        if (!typed) {
            errorMsgNode((INode*)retnode, ErrorInvType, "The closure's return value does not have a type.");
            return;
        }
        if (isExpNode(retnode->exp) && !inodeIsError(retnode->exp)) {
            INode *type = ((IExpNode*)retnode->exp)->vtype;
            if (itypeGetTypeDcl(type)->tag != VoidTag)
                sig->rettype = type;
        }
    }
    else {
        closureInferring = 1;
        inodeTypeCheck(tstate, &retnode->exp, sig->rettype);
        closureInferring = 0;
        if (!fnCallIsNever(retnode->exp) && !iexpCheckedCoerce(sig->rettype, &retnode->exp))
            errorMsgNode((INode*)info->lit, ErrorClosureRet,
                "The paths of this closure give different types, so its return type cannot be read off them: write the closure's return type, as in 'fn (x: i32) i32 { ... }'.");
    }
    returnJoinFn(tstate, retnode);
}

// ---------------------------------------------------------------------------
// Where a closure may not go: naming the variable that keeps it

ClosureCap *closureFirstCap(INode *type, int (*bad)(INode *fieldtype)) {
    INode *dcl = type ? itypeGetTypeDcl(type) : NULL;
    ClosureInfo *info = dcl ? closureOfStruct(dcl) : NULL;
    for (uint32_t c = 0; info != NULL && c < info->ncaps; ++c) {
        ClosureCap *cap = &info->caps[c];
        if (cap->field != NULL && cap->dcl != NULL && cap->field->vtype != NULL && bad(cap->field->vtype))
            return cap;
    }
    return NULL;
}

INode *closureCapValueType(ClosureCap *cap) {
    return cap->state ? cap->field->vtype : cap->dcl->vtype;
}

void closureCapAdvice(ClosureCap *cap, int valueok, char *buf, size_t size) {
    char *name = &cap->dcl->namesym->namestr;
    INode *valuetype = closureCapValueType(cap);
    INode *vartype = valuetype ? itypeGetTypeDcl(valuetype) : NULL;
    int varborrow = vartype && vartype->tag == RefTag && ((RefNode*)vartype)->region == borrowRef;
    if (cap->state)
        snprintf(buf, size,
            "Its list holds '%s' as its own: give it something that can go there (an Arc where it is an Rc, a value copied where it is a borrow).",
            name);
    else if (varborrow && (permGetFlags(((RefNode*)vartype)->perm) & MayWrite))
        snprintf(buf, size,
            "'%s' is itself a reference that may write ('&mut'), and a closure holding one is neither sent nor shared: list a copy of the value it reads, '[v = *%s]', if it only reads, or keep what it changes in an atomic or behind a lock ('Arc[Mutex, T]').",
            name, name);
    else if (cap->dcl->namesym == selfName)
        snprintf(buf, size,
            "It borrows 'self' because its body names members of the object it is in. Copy the members it needs into its list ('[tag = tag]'), or capture a counted handle to the object (an Rc or an Arc) instead of 'self'.");
    else if (valueok)
        snprintf(buf, size,
            "List '%s' to copy (or move) it into the closure instead of borrowing it: 'fn (...) [%s] ... { ... }'.",
            name, name);
    else
        snprintf(buf, size,
            "'%s' could not go there even by value: hold it in a form that can (a counted owner that is atomic, an Arc, for an Rc), then list it: '[%s]'.",
            name, name);
}
