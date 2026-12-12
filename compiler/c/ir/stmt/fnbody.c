/** Method bodies made on demand (fnbody.h)
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"
#include "../../shared/error.h"

#include <string.h>
#include <stdio.h>
int fnBodyAll = 0;
int fnBodyFlowing = 0;
int fnBodyImportedEager = 0;
ModuleNode *fnBodyExportRoot = NULL;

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
    FnDclNode *sigfrom;     // The method whose signature to copy, while 'sigdeferred' (fndcl.h)
    INode *tmpl;            // The body to copy: a template's, or a trait's default
    FnDclNode *source;      // Instead, a default whose own body is not made either:
                            // that one is given a body first, and it is copied
    uint8_t checkable;     // Type check reached where the body would be checked
    uint8_t queued;         // Already waiting in the queue
    uint8_t sigfailed;      // Its signature was refused: its body gets no flow analysis
    uint8_t imported;       // Not a copy: an imported actor's method, 'value' its own body,
                            // checked only if an analysis reads it (fnBodyDeferImported)
    uint32_t globals;       // The globals noted when type check passed its body by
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

int fnBodyDeferImported(FnDclNode *fn, int sigfailed) {
    if (fnBodyAll || fnBodyImportedEager || fn->value == NULL || fn->value->tag != BlockTag
        || fn->genericinfo != NULL || fn->closure != NULL || (fn->flags & (FlagExtern | FlagInline))
        || (fn->dclinfo.facts & DclIntrinsic) || fnDclIsCompute(fn) || dclIsInstance((INode *)fn))
        return 0;
    INode *owner = inodeGetOwner((INode *)fn);
    // The state's methods as written, and those 'actor' generated: the latter call the
    // former, so checking them would read every state body (shapeDemandCallees)
    if (owner == NULL || owner->tag != StructTag
        || !(actorIsState(owner) || (inodeGetDclInfo(owner)->facts & DclActorGen)))
        return 0;
    // A module this compile does not generate is another package's, reached through its
    // include file: that package's own compile checked this body and generates it
    ModuleNode *mod = dclInfoGetModule((INode *)fn);
    if (mod == NULL || (mod->flags & FlagGenMod))
        return 0;
    // A generator's method is lowered together with its type
    if (yieldAny() && (yieldGenOf(fn) || yieldGenOfCtor(fn)))
        return 0;
    FnBodyLater *later = (FnBodyLater *)memAllocBlk(sizeof(FnBodyLater));
    memset(later, 0, sizeof(FnBodyLater));
    later->imported = 1;
    fn->later = later;
    fnBodyNoteCheckable(fn, sigfailed);
    return 1;
}

int fnBodyImportedUnchecked(FnDclNode *fn) {
    return fn->later != NULL && fn->later->imported;
}

static CloneDclMap *fnBodyMapCopy(uint32_t from, uint32_t *count) {
    *count = cloneDclPush() - from;
    if (*count == 0)
        return NULL;
    CloneDclMap *map = (CloneDclMap *)memAllocBlk(*count * sizeof(CloneDclMap));
    memcpy(map, cloneDclEntry(from), *count * sizeof(CloneDclMap));
    return map;
}

FnBodyContext *fnBodyContextNew(CloneState *cstate, uint32_t mapfrom) {
    FnBodyContext *context = (FnBodyContext *)memAllocBlk(sizeof(FnBodyContext));
    context->instnode = cstate->instnode;
    context->selftype = cstate->selftype;
    context->parms = cstate->parms;
    context->args = cstate->args;
    context->scope = cstate->scope;
    context->map = fnBodyMapCopy(mapfrom, &context->nmap);
    return context;
}

void fnBodyCloneLater(CloneState *cstate, FnBodyContext *context, FnDclNode *newnode, FnDclNode *oldfn) {
    FnBodyLater *later = (FnBodyLater *)memAllocBlk(sizeof(FnBodyLater));
    later->context = context;
    later->tmpl = oldfn->value;
    later->source = oldfn->later ? oldfn : NULL;
    later->checkable = 0;
    later->queued = 0;
    later->sigfailed = 0;
    later->globals = UINT32_MAX;
    later->sigfrom = NULL;

    // A generic method's copy waits for its signature too: nothing instantiates most of
    // them, and each would clone every type its signature names (fnbody.h, fnSigFill)
    if (newnode->genericinfo != NULL) {
        later->sigfrom = oldfn;
        later->map = NULL;
        later->nmap = 0;
        newnode->vtype = NULL;
        newnode->sigdeferred = 1;
        newnode->value = oldfn->value;
        newnode->later = later;
        return;
    }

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

// May a default copied into 'node' wait for a use? Not in a template, whose
// instances' copies wait instead; nor where an importer could call the copy with
// nothing here referring to it: a library's own types, unless 'node' is an
// instance, which every object that uses it defines
static int fnBodyDefaultOwnerMayWait(StructNode *node) {
    if (node->genericinfo)
        return 0;
    if (dclIsInstance((INode *)node))
        return 1;
    INode *owner;
    for (owner = inodeGetOwner((INode *)node); owner && owner->tag != ModuleTag; owner = inodeGetOwner(owner)) {
        if (owner->tag == StructTag && ((StructNode *)owner)->genericinfo)
            return 0;
    }
    ModuleNode *mod = (ModuleNode *)owner;
    if (mod && modIsTemplate(mod))
        return 0;
    if (fnBodyExportRoot == NULL)
        return 1;
    while (mod && mod->dclinfo.owner)
        mod = dclInfoGetModule(mod->dclinfo.owner);
    return mod != NULL && mod != fnBodyExportRoot;
}

// A name something calls with no reference to it in a checked tree. A type may
// declare the region or lock trait that makes it one after this default is
// copied, so these names are made at once whatever the type declares
static int fnBodyDefaultFoundByName(Name *name) {
    return name != NULL && (name == finalName || name == initMethodName || name == freeMethodName
        || name == allocMethodName || name == aliasRefMethodName || name == dealiasRefMethodName
        || name == markMethodName || name == writeBarrierMethodName || name == visitMethodName
        || name == acquireMutMethodName || name == releaseMutMethodName
        || name == acquireReadMethodName || name == releaseReadMethodName);
}

FnDclNode *fnBodyCopyDefault(CloneState *cstate, FnBodyContext **context, uint32_t mapfrom,
        StructNode *node, FnDclNode *source) {
    if (fnBodyAll || !fnBodyMayWait(node, source) || (source->dclinfo.facts & DclCName)
        || fnBodyDefaultFoundByName(source->namesym) || fnBodyDefaultFoundByName(source->overloadsym)
        || !fnBodyDefaultOwnerMayWait(node))
        return (FnDclNode *)cloneNode(cstate, (INode *)source);
    if (*context == NULL)
        *context = fnBodyContextNew(cstate, mapfrom);
    FnDclNode *copy = cloneFnDclShell(source);
    fnBodyCloneLater(cstate, *context, copy, source);
    // As cloneNode marks every copy with what made it
    if (cstate->instnode)
        copy->instnode = cstate->instnode;
    return copy;
}

void fnBodyNoteCheckable(FnDclNode *fn, int sigfailed) {
    fn->later->checkable = 1;
    fn->later->sigfailed = sigfailed;
    // Its flow walk asks which globals could be another way to what a borrow
    // points into, of those type checked so far (reshape.h). That is answered as
    // here, where the body would have been checked, not as wherever it is made:
    // its module's globals are checked now, as that check would have, and counted
    modDemandGlobals(dclInfoGetModule((INode *)fn));
    fn->later->globals = reshapeGlobalCount();
}

FnDclNode *fnSigPeek(FnDclNode *fn) {
    while (fn->sigdeferred && fn->later->sigfrom != NULL)
        fn = fn->later->sigfrom;
    return fn;
}

void fnSigFill(FnDclNode *fn) {
    if (!fn->sigdeferred)
        return;
    FnBodyLater *later = fn->later;
    fn->sigdeferred = 0;
    FnDclNode *from = later->sigfrom;
    later->sigfrom = NULL;
    // Copied from a copy that waits as well: its signature first
    fnSigDemand(from);
    FnBodyContext *context = later->context;
    CloneState cstate;
    clonePushState(&cstate, context->instnode, context->selftype, context->scope, context->parms, context->args);
    uint32_t pos = cloneDclPush();
    for (uint32_t i = 0; i < context->nmap; ++i)
        cloneDclSetMap(context->map[i].original, context->map[i].clone);
    uint32_t dclpos = cloneDclPush();
    nametblHookPush();
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(fn->genericinfo->parms, cnt, nodesp))
        nametblHookNode(((GenVarDclNode *)*nodesp)->namesym, *nodesp);
    fn->vtype = cloneNode(&cstate, from->vtype);
    if (from->where)
        fn->where = cloneNodes(&cstate, from->where);
    later->map = fnBodyMapCopy(dclpos, &later->nmap);
    nametblHookPop();
    cloneDclPop(pos);
    clonePopState();
}

// A new copy of the body 'fn' waits for
static INode *fnBodyClone(FnDclNode *fn, FnBodyLater *later) {
    fnSigDemand(fn);
    FnBodyContext *context = later->context;
    // A default copied from a default not made: that one's body first
    INode *tmpl = later->source ? fnBodySource(later->source) : later->tmpl;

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
    INode *body = cloneNode(&cstate, tmpl);
    if (generic)
        nametblHookPop();
    cloneDclPop(dclpos);
    clonePopState();
    return body;
}

void fnBodyMake(FnDclNode *fn) {
    FnBodyLater *later = fn->later;
    if (later == NULL)
        return;
    fnSigDemand(fn);
    fn->later = NULL;
    if (!later->imported)
        fn->value = fnBodyClone(fn, later);
}

INode *fnBodySource(FnDclNode *fn) {
    // (An imported actor's method holds its own body)
    if (fn->later == NULL || fn->later->imported)
        return fn->value;
    // A method still to be checked keeps waiting: made here, it never would be, so
    // what copies from it is given a copy of its own
    if (fn->later->checkable && fn->genericinfo == NULL)
        return fnBodyClone(fn, fn->later);
    fnBodyMake(fn);
    return fn->value;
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
        fprintf(stderr, "TRACE demand %s queued checking=%d flowing=%d\n", fn->namesym ? &fn->namesym->namestr : "?", (int)fnBodyChecking(fn), (int)fnBodyFlowing);
        fnBodyQueue((INode *)fn);
        return;
    }
    int checkable = fn->later->checkable;
    int sigfailed = fn->later->sigfailed;
    uint32_t globals = fn->later->globals;
    // A body first wanted inside a silent trial is checked aloud: its errors are its own
    int svsilent = errorSilent;
    errorSilent = 0;
    fnBodyMake(fn);
    if (checkable && fn->genericinfo == NULL) {
        INode *owner = inodeGetOwner((INode *)fn);
        if (owner && owner->tag == StructTag) {
            uint32_t svglobals = reshapeGlobalLimit(globals);
            structBodyCheck((StructNode *)owner, fn, sigfailed);
            reshapeGlobalLimit(svglobals);
        }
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
    // An imported actor's method is never generated here, so a reference asks nothing of it
    if (fn->later == NULL || fn->later->imported || (fn->later->queued && !fnBodyChecking(fn)))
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

static void reachDying(FnDclNode *fn, void *ctx) {
    reachAdd((ReachSet *)ctx, fn);
}

static int reachNode(INode *node, void *ctx) {
    // What a release runs is reached too, though no name says so
    shapeDeathFns(node, reachDying, ctx);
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
    if (fnBodyAll || structLayoutInFlight() || fnBodyFlowing) {
        fprintf(stderr, "TRACE reach %s refused all=%d layout=%d flowing=%d\n", fn->namesym ? &fn->namesym->namestr : "?", (int)fnBodyAll, (int)structLayoutInFlight(), (int)fnBodyFlowing);
        return;
    }
    ReachSet set = {NULL, 0, 0, ++reachMark};
    fprintf(stderr, "TRACE reach-start %s done=%d mark=%u/%u\n", fn->namesym ? &fn->namesym->namestr : "?", (int)fn->reachdone, (unsigned)fn->reachmark, (unsigned)set.mark);
    reachAdd(&set, fn);
    int complete = 1;
    for (uint32_t i = 0; i < set.used; ++i) {
        FnDclNode *next = set.fns[i];
        fprintf(stderr, "TRACE reach-visit %s later=%d typed=%d\n", next->namesym ? &next->namesym->namestr : "?", next->later != NULL, (int)((next->dclinfo.facts & DclBodyTyped) != 0));
        if (next->later)
            fnBodyDemand(next);
        fprintf(stderr, "TRACE  after demand %s later=%d typed=%d tc=%d\n", next->namesym ? &next->namesym->namestr : "?", next->later != NULL, (int)((next->dclinfo.facts & DclBodyTyped) != 0), (int)((next->flags & TypeChecked) != 0));
        if (next->later || !(next->dclinfo.facts & DclBodyTyped)) {
            if (next->value && !(next->flags & FlagExtern) && !(next->dclinfo.facts & DclIntrinsic))
                complete = 0;
            continue;
        }
        siVisit(next->value, reachNode, &set);
        FnSigNode *sig = (FnSigNode *)next->vtype;
        for (uint32_t p = 0; p < sig->parms->used; ++p)
            shapeDeathFns(nodesGet(sig->parms, p), reachDying, &set);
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
