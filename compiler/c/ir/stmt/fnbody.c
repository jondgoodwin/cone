/** A generic type instance's method bodies, made on demand (fnbody.h)
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"
#include "../../shared/error.h"

#include <string.h>
int fnBodyAll = 0;
int fnBodyFlowing = 0;

// A declaration's type check is under way (its TypeChecking mark stays once done)
#define fnBodyChecking(fn) (((fn)->flags & (TypeChecked | TypeChecking)) == TypeChecking)

struct FnBodyContext {
    INode *instnode;        // The use that made the instance
    INode *selftype;        // The instance itself
    Nodes *parms;           // The generic's parameters, and the arguments bound to them
    Nodes *args;
    CloneDclMap *map;       // What the clone of the instance mapped when its members were filled
    uint32_t nmap;
    uint16_t scope;
};

struct FnBodyLater {
    FnBodyContext *context;
    CloneDclMap *map;       // What the signature's clone mapped: the parameters
    uint32_t nmap;
    INode *tmpl;            // The template's body
    uint8_t checkable;      // Type check reached where the body would be checked
    uint8_t queued;         // Already waiting in the queue
    uint8_t sigfailed;      // Its signature was refused: its body gets no flow analysis
};

// Bodies waiting to be made, and checked bodies waiting to be walked. Both only grow
typedef struct {
    INode **nodes;
    uint32_t used;
    uint32_t avail;
    uint32_t next;
} BodyList;

static BodyList bodyQueue = {NULL, 0, 0, 0};
static BodyList bodyRoots = {NULL, 0, 0, 0};
static BodyList bodyTraced = {NULL, 0, 0, 0};

static void bodyListAdd(BodyList *list, INode *node) {
    if (list->used == list->avail) {
        uint32_t avail = list->avail ? list->avail * 2 : 256;
        INode **nodes = (INode **)memAllocBlk(avail * sizeof(INode *));
        if (list->used)
            memcpy(nodes, list->nodes, list->used * sizeof(INode *));
        list->nodes = nodes;
        list->avail = avail;
    }
    list->nodes[list->used++] = node;
}

// A method generation finds by its name, or one a drop calls: no reference in the
// tree names it, so it is made with its instance, as before. A drop calls 'final';
// a region's and a lock permission's are found where a reference is made with one
// ('gcTraceElements' and its cursor's 'next' are queued by the traced type's check)
static int fnBodyFoundByName(StructNode *template, Name *name) {
    if (name == NULL)
        return 0;
    if (name == finalName)
        return 1;
    if (!structDeclaresTrait(template, regionRefTrait) && !structDeclaresTrait(template, lockPermTrait))
        return 0;
    return name == initMethodName || name == freeMethodName || name == allocMethodName
        || name == aliasRefMethodName || name == dealiasRefMethodName || name == markMethodName
        || name == writeBarrierMethodName || name == visitMethodName
        || name == acquireMutMethodName || name == releaseMutMethodName
        || name == acquireReadMethodName || name == releaseReadMethodName;
}

int fnBodyMayWait(StructNode *template, FnDclNode *oldfn) {
    if (oldfn->value == NULL || oldfn->value->tag != BlockTag || oldfn->gen != NULL || oldfn->closure != NULL
        || (oldfn->flags & FlagExtern) || (oldfn->dclinfo.facts & DclIntrinsic) || fnDclIsCompute(oldfn)
        || fnBodyFoundByName(template, oldfn->namesym) || fnBodyFoundByName(template, oldfn->overloadsym))
        return 0;
    // An actor's methods and a generator's are lowered together with their type
    if (actorIsState((INode *)template) || (template->dclinfo.facts & DclActorGen))
        return 0;
    if (yieldAny() && (yieldGenOfStruct((INode *)template) || yieldGenOf(oldfn) || yieldGenOfCtor(oldfn)))
        return 0;
    return 1;
}

static CloneDclMap *fnBodyMapCopy(uint32_t from, uint32_t *count) {
    *count = cloneDclPush() - from;
    if (*count == 0)
        return NULL;
    CloneDclMap *map = (CloneDclMap *)memAllocBlk(*count * sizeof(CloneDclMap));
    memcpy(map, cloneDclEntry(from), *count * sizeof(CloneDclMap));
    return map;
}

FnBodyContext *fnBodyContextNew(CloneState *cstate) {
    FnBodyContext *context = (FnBodyContext *)memAllocBlk(sizeof(FnBodyContext));
    context->instnode = cstate->instnode;
    context->selftype = cstate->selftype;
    context->parms = cstate->parms;
    context->args = cstate->args;
    context->scope = cstate->scope;
    context->map = fnBodyMapCopy(0, &context->nmap);
    return context;
}

void fnBodyCloneLater(CloneState *cstate, FnBodyContext *context, FnDclNode *newnode, FnDclNode *oldfn) {
    if (oldfn->later)
        fnBodyMake(oldfn);
    FnBodyLater *later = (FnBodyLater *)memAllocBlk(sizeof(FnBodyLater));
    later->context = context;
    later->tmpl = oldfn->value;
    later->checkable = 0;
    later->queued = 0;
    later->sigfailed = 0;

    uint32_t dclpos = cloneDclPush();
    int generic = newnode->genericinfo != NULL;
    if (generic) {
        nametblHookPush();
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(newnode->genericinfo->parms, cnt, nodesp))
            nametblHookNode(((GenVarDclNode *)*nodesp)->namesym, *nodesp);
    }
    newnode->vtype = cloneNode(cstate, oldfn->vtype);
    if (oldfn->where)
        newnode->where = cloneNodes(cstate, oldfn->where);
    later->map = fnBodyMapCopy(dclpos, &later->nmap);
    if (generic)
        nametblHookPop();
    cloneDclPop(dclpos);

    newnode->value = oldfn->value;      // "has a body"; made by fnBodyMake
    newnode->later = later;
}

void fnBodyNoteCheckable(FnDclNode *fn, int sigfailed) {
    fn->later->checkable = 1;
    fn->later->sigfailed = sigfailed;
}

void fnBodyMake(FnDclNode *fn) {
    FnBodyLater *later = fn->later;
    if (later == NULL)
        return;
    fn->later = NULL;
    FnBodyContext *context = later->context;

    CloneState cstate;
    clonePushState(&cstate, context->instnode, context->selftype, context->scope, context->parms, context->args);
    uint32_t dclpos = cloneDclPush();
    for (uint32_t i = 0; i < context->nmap; ++i)
        cloneDclSetMap(context->map[i].original, context->map[i].clone);
    for (uint32_t i = 0; i < later->nmap; ++i)
        cloneDclSetMap(later->map[i].original, later->map[i].clone);
    int generic = fn->genericinfo != NULL;
    if (generic) {
        nametblHookPush();
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(fn->genericinfo->parms, cnt, nodesp))
            nametblHookNode(((GenVarDclNode *)*nodesp)->namesym, *nodesp);
    }
    fn->value = cloneNode(&cstate, later->tmpl);
    if (generic)
        nametblHookPop();
    cloneDclPop(dclpos);
    clonePopState();
}

void fnBodyDemand(FnDclNode *fn) {
    if (fn->later == NULL)
        return;
    // Its signature first, as any use of it asks
    if (!(fn->flags & (TypeChecked | TypeChecking)))
        fnCallDemandCandidates((INode *)fn);
    if (fn->later == NULL)
        return;
    // A signature under way, or a flow walk: it waits in the queue
    if (fnBodyChecking(fn) || fnBodyFlowing) {
        fnBodyQueue((INode *)fn);
        return;
    }
    int checkable = fn->later->checkable;
    int sigfailed = fn->later->sigfailed;
    // A body first wanted inside a silent trial is checked aloud: its errors are its own
    int svsilent = errorSilent;
    errorSilent = 0;
    fnBodyMake(fn);
    if (checkable && fn->genericinfo == NULL) {
        INode *owner = inodeGetOwner((INode *)fn);
        if (owner && owner->tag == StructTag)
            structBodyCheck((StructNode *)owner, fn, sigfailed);
    }
    errorSilent = svsilent;
}

void fnBodyQueue(INode *binding) {
    if (binding == NULL)
        return;
    if (binding->tag == FnOverloadDclTag) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((FnOverloadDclNode *)binding)->overloads, cnt, nodesp))
            fnBodyQueue(*nodesp);
        return;
    }
    if (binding->tag != FnDclTag)
        return;
    FnDclNode *fn = (FnDclNode *)binding;
    if (fn->later == NULL || (fn->later->queued && !fnBodyChecking(fn)))
        return;
    fn->later->queued = 1;
    bodyListAdd(&bodyQueue, binding);
}

// A traversal for fnBodyDemandReach: what it has reached, and has still to read
typedef struct {
    FnDclNode **fns;
    uint32_t used;
    uint32_t avail;
    uint32_t mark;
} ReachSet;

static uint32_t reachMark = 0;

static void reachAdd(ReachSet *set, FnDclNode *fn) {
    if (fn->reachdone || fn->reachmark == set->mark)
        return;
    fn->reachmark = set->mark;
    if (set->used == set->avail) {
        uint32_t avail = set->avail ? set->avail * 2 : 64;
        FnDclNode **fns = (FnDclNode **)memAllocBlk(avail * sizeof(FnDclNode *));
        if (set->used)
            memcpy(fns, set->fns, set->used * sizeof(FnDclNode *));
        set->fns = fns;
        set->avail = avail;
    }
    set->fns[set->used++] = fn;
}

static int reachNode(INode *node, void *ctx) {
    if (isNameUseNode(node)) {
        INode *dcl = ((NameUseNode *)node)->dclnode;
        if (dcl && dcl->tag == FnDclTag)
            reachAdd((ReachSet *)ctx, (FnDclNode *)dcl);
    }
    return 0;
}

void fnBodyDemandReach(FnDclNode *fn) {
    // A body must wait for layouts, as the members of a type do, and for a flow
    // walk to end
    if (fnBodyAll || structLayoutInFlight() || fnBodyFlowing)
        return;
    ReachSet set = {NULL, 0, 0, ++reachMark};
    reachAdd(&set, fn);
    int complete = 1;
    for (uint32_t i = 0; i < set.used; ++i) {
        FnDclNode *next = set.fns[i];
        if (next->later)
            fnBodyDemand(next);
        if (next->later || !(next->dclinfo.facts & DclBodyTyped)) {
            if (next->value && !(next->flags & FlagExtern) && !(next->dclinfo.facts & DclIntrinsic))
                complete = 0;
            continue;
        }
        siVisit(next->value, reachNode, &set);
    }
    // Everything reachable was read: nothing beyond these needs looking at again
    if (complete) {
        for (uint32_t i = 0; i < set.used; ++i)
            set.fns[i]->reachdone = 1;
    }
}

void fnBodyDemandReachAll(INode *binding) {
    if (binding->tag == FnDclTag)
        fnBodyDemandReach((FnDclNode *)binding);
    else if (binding->tag == FnOverloadDclTag) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((FnOverloadDclNode *)binding)->overloads, cnt, nodesp))
            fnBodyDemandReachAll(*nodesp);
    }
}

void fnBodyRoot(INode *node) {
    if (!fnBodyAll && node != NULL)
        bodyListAdd(&bodyRoots, node);
}

// The references a checked tree makes to functions whose bodies are not made
static int fnBodyWalkNode(INode *node, void *ctx) {
    if (isNameUseNode(node)) {
        INode *dcl = ((NameUseNode *)node)->dclnode;
        if (dcl && (dcl->tag == FnDclTag || dcl->tag == FnOverloadDclTag))
            fnBodyQueue(dcl);
    }
    else if (node->tag == ConstDclTag)
        siVisit(((ConstDclNode *)node)->value, fnBodyWalkNode, ctx);
    return 0;
}

int fnBodyPending(void) {
    return bodyRoots.next < bodyRoots.used || bodyQueue.next < bodyQueue.used
        || bodyTraced.next < bodyTraced.used;
}

void fnBodyTraced(StructNode *type) {
    if (!fnBodyAll)
        bodyListAdd(&bodyTraced, (INode *)type);
}

// The trace of a type holding a traced reference, asked once every layout is done
static void fnBodyTracedType(StructNode *type) {
    if (!itypeHoldsTraced((INode *)type))
        return;
    INode *meth = iNsTypeFindFnField((INsTypeNode *)type, gcTraceElementsMethodName);
    if (meth == NULL || meth->tag != FnDclTag)
        return;
    fnBodyQueue(meth);
    FnSigNode *sig = (FnSigNode *)itypeGetTypeDcl(((FnDclNode *)meth)->vtype);
    INode *cursor = itypeGetTypeDcl(sig->rettype);
    if (cursor->tag == StructTag)
        fnBodyQueue(iNsTypeFindFnField((INsTypeNode *)cursor, nextName));
}

void fnBodyDrain(void) {
    while (fnBodyPending()) {
        if (bodyRoots.next < bodyRoots.used) {
            INode *root = bodyRoots.nodes[bodyRoots.next++];
            INode *tree = root;
            switch (root->tag) {
            case FnDclTag:
                if (((FnDclNode *)root)->later != NULL)
                    continue;
                tree = ((FnDclNode *)root)->value;
                break;
            case VarDclTag:
                tree = ((VarDclNode *)root)->value;
                break;
            case ConstDclTag:
                tree = ((ConstDclNode *)root)->value;
                break;
            case FieldDclTag:
                tree = ((FieldDclNode *)root)->value;
                break;
            }
            siVisit(tree, fnBodyWalkNode, NULL);
            continue;
        }
        if (bodyTraced.next < bodyTraced.used) {
            fnBodyTracedType((StructNode *)bodyTraced.nodes[bodyTraced.next++]);
            continue;
        }
        FnDclNode *fn = (FnDclNode *)bodyQueue.nodes[bodyQueue.next++];
        if (fn->later == NULL)
            continue;
        fn->later->queued = 0;
        // A signature that cannot be finished now is left unmade
        if (fnBodyChecking(fn))
            continue;
        fnBodyDemand(fn);
    }
}
