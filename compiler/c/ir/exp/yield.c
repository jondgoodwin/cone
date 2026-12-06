/** Handling for 'yield' nodes: a generator's seam
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"

#include <stdio.h>
#include <string.h>

// ---- The generators made so far ----------------------------------------------

static GenInfo **gens = NULL;
static uint32_t gencnt = 0;
static uint32_t genmax = 0;

GenInfo *yieldGenNew(FnDclNode *step, StructNode *gen, FnDclNode *none) {
    GenInfo *info = (GenInfo *)memAllocBlk(sizeof(GenInfo));
    memset(info, 0, sizeof(GenInfo));
    info->step = step;
    info->gen = gen;
    info->none = none;
    if (gencnt == genmax) {
        uint32_t newmax = genmax ? genmax * 2 : 8;
        GenInfo **grown = (GenInfo **)memAllocBlk(newmax * sizeof(GenInfo *));
        if (gencnt)
            memcpy(grown, gens, gencnt * sizeof(GenInfo *));
        gens = grown;
        genmax = newmax;
    }
    gens[gencnt++] = info;
    return info;
}

GenInfo *yieldGenOf(FnDclNode *step) {
    for (uint32_t i = 0; i < gencnt; ++i) {
        if (gens[i]->step == step)
            return gens[i];
    }
    return NULL;
}

GenInfo *yieldGenOfStruct(INode *type) {
    for (uint32_t i = 0; i < gencnt; ++i) {
        if ((INode *)gens[i]->gen == type)
            return gens[i];
    }
    return NULL;
}

GenInfo *yieldGenOfCtor(FnDclNode *ctor) {
    for (uint32_t i = 0; i < gencnt; ++i) {
        if (gens[i]->ctor == ctor)
            return gens[i];
    }
    return NULL;
}

// The template's step and none are found in the copy by name, and its state by
// the field of that name. The copy's shells exist when this is called, and a
// body is not needed to know which they are
void yieldGenCloned(StructNode *template, StructNode *copy) {
    GenInfo *orig = yieldGenOfStruct((INode *)template);
    if (orig == NULL || orig->step == NULL || orig->none == NULL || orig->state == NULL)
        return;
    FnDclNode *step = NULL, *none = NULL;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&copy->nodelist, cnt, nodesp)) {
        if ((*nodesp)->tag != FnDclTag)
            continue;
        Name *name = ((FnDclNode *)*nodesp)->namesym;
        if (name == orig->step->namesym)
            step = (FnDclNode *)*nodesp;
        else if (name == orig->none->namesym)
            none = (FnDclNode *)*nodesp;
    }
    if (step == NULL || none == NULL)
        return;
    GenInfo *info = yieldGenNew(step, copy, none);
    info->recv = orig->recv;
    info->recvtype = orig->recvtype;
    info->twoway = orig->twoway;
    info->isasync = orig->isasync;
    info->parmuser = orig->parmuser;
    info->parmhidden = orig->parmhidden;
    info->nparms = orig->nparms;
    for (nodelistFor(&copy->fields, cnt, nodesp)) {
        if (((FieldDclNode *)*nodesp)->namesym == orig->state->namesym)
            info->state = (FieldDclNode *)*nodesp;
    }
}

Name *yieldGenParmHidden(GenInfo *info, Name *user) {
    for (uint32_t i = 0; i < info->nparms; ++i) {
        if (info->parmuser[i] == user)
            return info->parmhidden[i];
    }
    return NULL;
}

SeamVar *yieldSeamVars(INode *seam, uint32_t *nseamvars) {
    if (seam->tag == AwaitTag) {
        *nseamvars = ((AwaitNode *)seam)->nseamvars;
        return ((AwaitNode *)seam)->seamvars;
    }
    *nseamvars = ((YieldNode *)seam)->nseamvars;
    return ((YieldNode *)seam)->seamvars;
}

uint32_t yieldSeamNo(INode *seam) {
    return seam->tag == AwaitTag ? ((AwaitNode *)seam)->seamno : ((YieldNode *)seam)->yieldno;
}

// The seams of the two kinds share the numbers the state takes
void yieldSplitRegister(GenInfo *info, Nodes *yields, Nodes *awaits) {
    info->flowed = 1;
    info->yields = NULL;
    uint32_t no = 0;
    INode **nodesp;
    uint32_t cnt;
    if (yields) {
        for (nodesFor(yields, cnt, nodesp)) {
            ((YieldNode *)*nodesp)->yieldno = ++no;
            if (info->yields == NULL)
                info->yields = newNodes(4);
            nodesAdd(&info->yields, *nodesp);
        }
    }
    if (awaits) {
        for (nodesFor(awaits, cnt, nodesp)) {
            ((AwaitNode *)*nodesp)->seamno = ++no;
            if (info->yields == NULL)
                info->yields = newNodes(4);
            nodesAdd(&info->yields, *nodesp);
        }
    }
}

Nodes *yieldFrameVars(GenInfo *info) {
    if (!info->flowed)
        return NULL;
    Nodes *vars = newNodes(4);
    if (info->yields == NULL)
        return vars;
    INode **yp;
    uint32_t ycnt;
    for (nodesFor(info->yields, ycnt, yp)) {
        uint32_t nseamvars;
        SeamVar *seamvars = yieldSeamVars(*yp, &nseamvars);
        for (uint32_t i = 0; i < nseamvars; ++i) {
            if (!yieldFrameKeeps(&seamvars[i]))
                continue;
            int have = 0;
            INode **np;
            uint32_t ncnt;
            for (nodesFor(vars, ncnt, np))
                have |= *np == (INode *)seamvars[i].var;
            if (!have)
                nodesAdd(&vars, (INode *)seamvars[i].var);
        }
    }
    return vars;
}

int yieldAny() {
    return gencnt != 0;
}

// ---- The node ------------------------------------------------------------------

YieldNode *newYieldNode() {
    YieldNode *node;
    newNode(node, YieldNode, YieldTag);
    node->vtype = unknownType;
    node->exp = NULL;
    node->seamvars = NULL;
    node->nseamvars = 0;
    node->seamcap = 0;
    node->yieldno = 0;
    node->walked = 0;
    node->hollowed = NULL;
    return node;
}

// Clone yield: what a walk found at the seam is the original's own
INode *cloneYieldNode(CloneState *cstate, YieldNode *node) {
    YieldNode *newnode = memAllocBlk(sizeof(YieldNode));
    memcpy(newnode, node, sizeof(YieldNode));
    newnode->exp = cloneNode(cstate, node->exp);
    newnode->seamvars = NULL;
    newnode->nseamvars = 0;
    newnode->seamcap = 0;
    newnode->yieldno = 0;
    newnode->walked = 0;
    newnode->hollowed = NULL;
    return (INode *)newnode;
}

void yieldPrint(YieldNode *node) {
    inodeFprint("(yield, ");
    inodePrintNode(node->exp);
    inodeFprint(")");
}

void yieldNameRes(NameResState *pstate, YieldNode *node) {
    inodeNameRes(pstate, &node->exp);
}

// A yield hands the caller a borrow only of what outlives the call, as a
// 'return' does (returnFlowEscape): not of the generator's own locals, which
// are in its frame but not the caller's to hold
void yieldTypeCheck(TypeCheckState *pstate, YieldNode *node) {
    FnDclNode *fn = pstate->fn;
    GenInfo *info = fn ? yieldGenOf(fn) : NULL;
    if (info == NULL) {
        errorMsgNode((INode *)node, ErrorYieldPlace,
            "'yield' stands only in the body of a function declared with 'yields', a generator, which hands its caller a value and waits to be resumed there.");
        node->vtype = errorType;
        return;
    }
    FnSigNode *sig = (FnSigNode *)fn->vtype;
    if (!iexpTypeCheckCoerce(pstate, sig->rettype, &node->exp)) {
        errorMsgNode((INode *)node, ErrorInvType, "The value yielded does not match the type the generator yields");
        node->vtype = errorType;
        return;
    }
    returnFlowEscape(node->exp);
    node->vtype = (INode *)newVoidNode();
}
