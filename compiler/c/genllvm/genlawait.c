/** Generation of a split method: an actor's behaviour holding an 'await'
 * @file
 *
 * A seam ('await') is a return to the actor's dispatcher, not to the author:
 * the author wrote one method with one scope, so what the author can see --
 * when each value dies, and in which order -- is what the method would do if
 * it were not cut. So a split method is generated whole, more than once:
 *
 * - its first half is the method itself, entered as it always is. At each
 *   seam it gives back the locks whose borrows end there, builds the seam's
 *   record by moving into it every value the method still holds (flow's
 *   list, AwaitNode.seamvars, with the statement's temporaries and the values
 *   in flight across the seam), and returns. What follows the seam is
 *   generated into a block no path reaches;
 * - each seam's second half is the method again, as a function of its own
 *   whose entry moves the record's values back where they were and jumps to
 *   the block after that seam, the value awaited arriving as its result. What
 *   comes before the seam is generated too and reached by no path, unless a
 *   loop leads back to it. Every scope's end after the seam is the method's
 *   own, so each value dies where and in the order it would have.
 *
 * A second half is '<method>'<n>(self, record, result)': the record is one
 * struct, moved in, its values moved out into the locals they came from as it
 * begins; with nothing in it there is no record parameter, and an 'await'
 * whose value is void gives no result.
 *
 * A seam awaiting a message (AwaitNode.message) waits for its reply. What is
 * awaited is the handle's method sending the message awaited, whose last
 * argument is the request's envelope (genlAwaitReply): made as it is passed,
 * once the seam is laid out, it takes a slot in the actor's pending table for
 * a record that is not empty, and makes the reply's node, whose resume
 * message names the seam's resume function and the slot's id. The seam then
 * moves its record into the slot's block and returns. The reply's dispatch
 * calls the resume function (genlSeamResume), which takes the record out of
 * the table and calls the second half with it and the value returned; a
 * message that returns a value is answered there too, when its second half
 * returns one. The envelope such a message answers waits in its actor's state
 * while it runs (an Answer slot), and its seams carry it in their records.
 *
 * A seam awaiting an operation (AwaitNode.awaitable, an actors.Awaitable[R])
 * makes the same envelope once the operand is made, and hands the operation
 * to the actors package's startAwait with it; the answer comes back as a
 * reply does. Every record parked has a drop function
 * ('<method>'<n>.drop(record), genlSeamDrop), which the pending table calls
 * to abandon it, its values finalized and its second half never run, if its
 * actor dies with it parked.
 *
 * Under '--await-direct', which is for tests, a seam awaiting anything else
 * hands its record straight to its second half, with the value it awaited,
 * and returns what the second half returns. compiler/c/doc/phases/
 * generation.md, "A split method" and "A message's reply", is the note.
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir/ir.h"
#include "../shared/error.h"
#include "../coneopts.h"
#include "../ir/nametbl.h"
#include "genllvm.h"

#include <stdio.h>
#include <string.h>

// ---- Values in flight --------------------------------------------------------

int genlHasSeam(GenState *gen, INode *node) {
    return gen->seams != NULL && awaitWithin(node);
}

// A value a node generates that is a constant in every half alike, which
// need not be kept: it is the same after the seam
static int genlFlightConst(INode *node) {
    return node->tag == ULitTag || node->tag == FLitTag || node->tag == NilLitTag || node->tag == NullLitTag;
}

static LLVMValueRef genlFlightKeep(GenState *gen, LLVMValueRef val, INode *type) {
    LLVMValueRef slot = genlAlloca(gen, LLVMTypeOf(val), "flight");
    genlRootNote(gen, slot, type);
    LLVMBuildStore(gen->builder, val, slot);
    if (gen->flightcnt == gen->flightmax) {
        uint32_t newmax = gen->flightmax ? gen->flightmax * 2 : 16;
        GenFlight *flights = (GenFlight *)memAllocBlk(newmax * sizeof(GenFlight));
        if (gen->flightcnt)
            memcpy(flights, gen->flights, gen->flightcnt * sizeof(GenFlight));
        gen->flights = flights;
        gen->flightmax = newmax;
    }
    gen->flights[gen->flightcnt].slot = slot;
    gen->flights[gen->flightcnt++].type = type;
    return slot;
}

// Each node's value, in the order a seam gives them (awaitOrder). Where a
// later node holds a seam, each value made before it -- 'x' in
// 'two(x, await give())' -- is no variable's, and is used after the seam: it
// waits in a slot of its own, which the seam's record carries, and is read
// back once the last of them is made. A receiver or a borrow of a plain path
// written before it is made after it instead, and is no value in flight
void genlExprsAcross(GenState *gen, Nodes *nodes, LLVMValueRef *vals) {
    uint32_t cnt = nodes->used;
    uint32_t localorder[8];
    uint32_t *order = cnt <= 8 ? localorder : (uint32_t *)memAllocBlk(cnt * sizeof(uint32_t));
    uint32_t across = 0;    // How many lead the order up to the last node holding a seam
    if (gen->seams)
        across = awaitOrder(nodes, order);
    else {
        for (uint32_t i = 0; i < cnt; ++i)
            order[i] = i;
    }
    uint32_t mark = gen->flightcnt;
    LLVMValueRef *slots = across > 1 ? (LLVMValueRef *)memAllocBlk(across * sizeof(LLVMValueRef)) : NULL;
    for (uint32_t k = 0; k < cnt; ++k) {
        uint32_t i = order[k];
        INode *node = nodesGet(nodes, i);
        vals[i] = genlExpr(gen, node);
        if (k + 1 < across)
            slots[k] = genlFlightConst(node) ? NULL : genlFlightKeep(gen, vals[i], ((IExpNode *)node)->vtype);
    }
    if (across > 1) {
        for (uint32_t k = 0; k + 1 < across; ++k) {
            if (slots[k])
                vals[order[k]] = LLVMBuildLoad2(gen->builder, LLVMGetAllocatedType(slots[k]), slots[k], "inflight");
        }
        gen->flightcnt = mark;
    }
}

LLVMValueRef genlKeepAcross(GenState *gen, INode *node, INode *type, LLVMValueRef val) {
    return genlFlightConst(node) ? NULL : genlFlightKeep(gen, val, type);
}

LLVMValueRef genlKeptAcross(GenState *gen, LLVMValueRef slot, LLVMValueRef val, uint32_t mark) {
    gen->flightcnt = mark;
    return slot ? LLVMBuildLoad2(gen->builder, LLVMGetAllocatedType(slot), slot, "inflight") : val;
}

// ---- The indexes of a place, made before the place is reached ---------------

typedef struct GenPre {
    INode *index;           // An ArrIndex node
    LLVMValueRef *vals;     // The values of its arguments
} GenPre;

LLVMValueRef *genlPreOf(GenState *gen, INode *index) {
    for (uint32_t i = gen->precnt; i > 0; --i) {
        if (gen->pres[i - 1].index == index)
            return gen->pres[i - 1].vals;
    }
    return NULL;
}

int genlNeedsPre(GenState *gen, INode *place) {
    if (gen->seams == NULL || place->tag != ArrIndexTag || genlPreOf(gen, place))
        return 0;
    int rootseam;
    return awaitChainLevels(place, &rootseam) != NULL && !rootseam;
}

uint32_t genlPlacePre(GenState *gen, Nodes *places) {
    uint32_t mark = gen->precnt;
    // Every argument of the indexes concerned, one list, in the order written
    // and made as a call's arguments are
    Nodes *flat = newNodes(8);
    Nodes *levels = newNodes(8);
    INode **placep;
    uint32_t pcnt;
    for (nodesFor(places, pcnt, placep)) {
        int rootseam;
        Nodes *chain = awaitChainLevels(*placep, &rootseam);
        if (chain == NULL || rootseam)
            continue;
        INode **levelp;
        uint32_t lcnt;
        for (nodesFor(chain, lcnt, levelp)) {
            nodesAdd(&levels, *levelp);
            INode **argp;
            uint32_t acnt;
            for (nodesFor(((FnCallNode *)*levelp)->args, acnt, argp))
                nodesAdd(&flat, *argp);
        }
    }
    if (flat->used == 0)
        return mark;
    LLVMValueRef *vals = (LLVMValueRef *)memAllocBlk(flat->used * sizeof(LLVMValueRef));
    genlExprsAcross(gen, flat, vals);
    uint32_t at = 0;
    INode **levelp;
    uint32_t lcnt;
    for (nodesFor(levels, lcnt, levelp)) {
        if (gen->precnt == gen->premax) {
            uint32_t newmax = gen->premax ? gen->premax * 2 : 16;
            GenPre *grown = (GenPre *)memAllocBlk(newmax * sizeof(GenPre));
            if (gen->precnt)
                memcpy(grown, gen->pres, gen->precnt * sizeof(GenPre));
            gen->pres = grown;
            gen->premax = newmax;
        }
        gen->pres[gen->precnt].index = *levelp;
        gen->pres[gen->precnt++].vals = &vals[at];
        at += ((FnCallNode *)*levelp)->args->used;
    }
    return mark;
}

void genlPlacePreEnd(GenState *gen, uint32_t mark) {
    gen->precnt = mark;
}

// ---- Lock guards a seam gives back -------------------------------------------

LLVMValueRef genlHeldBegin(GenState *gen) {
    LLVMTypeRef i8 = LLVMInt8TypeInContext(gen->context);
    LLVMValueRef held = genlAlloca(gen, i8, "lock.held");
    LLVMBuildStore(gen->builder, LLVMConstInt(i8, 1, 0), held);
    return held;
}

LLVMBasicBlockRef genlHeldIf(GenState *gen, LLVMValueRef held) {
    LLVMTypeRef i8 = LLVMInt8TypeInContext(gen->context);
    LLVMValueRef now = LLVMBuildLoad2(gen->builder, i8, held, "held");
    LLVMValueRef is = LLVMBuildICmp(gen->builder, LLVMIntNE, now, LLVMConstInt(i8, 0, 0), "isheld");
    LLVMBasicBlockRef doblk = genlInsertBlock(gen, "lockheld");
    LLVMBasicBlockRef endblk = genlInsertBlock(gen, "lockdone");
    LLVMMoveBasicBlockBefore(doblk, endblk);
    LLVMBuildCondBr(gen->builder, is, doblk, endblk);
    LLVMPositionBuilderAtEnd(gen->builder, doblk);
    return endblk;
}

// Is this variable the actor's 'self', which the dispatcher lends afresh to
// each half rather than the record carrying it?
static int genlSeamIsSelf(SeamVar *sv) {
    return (sv->flags & SeamParm) && sv->var->namesym == selfName;
}

// Does the record carry this variable on its own account: it holds its value
// at the seam and is used after it or does something as it dies (flow's list),
// but for 'self', which is lent afresh, and a lock's guard, given back?
static int genlSeamCarries(SeamVar *sv) {
    return !genlSeamIsSelf(sv) && !(sv->flags & (SeamTemp | SeamGuard)) && (sv->flags & SeamOpen)
        && (sv->flags & (SeamLive | SeamDies));
}

// The seam's entry for a variable, or NULL if it has none
static SeamVar *genlSeamOfVar(AwaitNode *node, VarDclNode *var) {
    for (uint32_t i = 0; i < node->nseamvars; ++i) {
        if (node->seamvars[i].var == var)
            return &node->seamvars[i];
    }
    return NULL;
}

// ---- The seam ----------------------------------------------------------------

// The method's 'self', its first parameter
static VarDclNode *genlSplitSelf(FnDclNode *fnnode) {
    return (VarDclNode *)nodesGet(((FnSigNode *)itypeGetTypeDcl(fnnode->vtype))->parms, 0);
}

// The actor whose method is being split
static ActorInfo *genlSplitActor(FnDclNode *fnnode) {
    return actorOfState(inodeGetOwner((INode *)fnnode));
}

// Does the split method answer a request through its actor's Answer slot,
// which its seams carry? A message returning a value does
static int genlSplitAnswers(FnDclNode *fnnode) {
    ActorInfo *info = genlSplitActor(fnnode);
    INode *rettype = itypeGetTypeDcl(((FnSigNode *)itypeGetTypeDcl(fnnode->vtype))->rettype);
    return info && info->answer && rettype->tag != VoidTag;
}

// The address of one of the state's hidden fields, from the state's address
static LLVMValueRef genlStateField(GenState *gen, ActorInfo *info, LLVMValueRef st, FieldDclNode *field) {
    return LLVMBuildStructGEP2(gen->builder, genlType(gen, (INode *)info->state), st, field->index,
        &field->namesym->namestr);
}

// The state's address, in the half being generated
static LLVMValueRef genlSplitState(GenState *gen) {
    VarDclNode *self = genlSplitSelf(gen->fndcl);
    return LLVMBuildLoad2(gen->builder, genlType(gen, self->vtype), self->llvmvar, "self");
}

// A call of a Cone function generation names itself: the actors package's,
// or one an actor's declaration generated
static LLVMValueRef genlCallFn(GenState *gen, FnDclNode *fn, LLVMValueRef *args, unsigned nargs, const char *name) {
    if (fn->llvmvar == NULL)
        genlGloFnName(gen, fn);
    return LLVMBuildCall2(gen->builder, LLVMGlobalGetValueType(fn->llvmvar), fn->llvmvar, args, nargs, name);
}

// Whether what a seam awaits gives a value, which its second half receives
static int genlSeamHasResult(AwaitNode *node) {
    INode *type = itypeGetTypeDcl(node->vtype);
    return type != unknownType && type->tag != VoidTag;
}

static void genlSeamField(GenSeamField **fields, uint32_t *cnt, uint32_t *max, GenSeamField *field) {
    if (*cnt == *max) {
        uint32_t newmax = *max ? *max * 2 : 8;
        GenSeamField *grown = (GenSeamField *)memAllocBlk(newmax * sizeof(GenSeamField));
        if (*cnt)
            memcpy(grown, *fields, *cnt * sizeof(GenSeamField));
        *fields = grown;
        *max = newmax;
    }
    (*fields)[(*cnt)++] = *field;
}

// The LLVM type of a record's field
static LLVMTypeRef genlSeamFieldType(GenState *gen, GenSeamField *field) {
    switch (field->kind) {
    case GenSeamFlag:
        return LLVMInt8TypeInContext(gen->context);
    case GenSeamFlight:
        return LLVMGetAllocatedType(gen->flights[gen->flightbase + field->at].slot);
    default:
        return genlType(gen, field->type);
    }
}

// Where a record's field is, in the half being generated
static LLVMValueRef genlSeamFieldAt(GenState *gen, GenSeamField *field) {
    switch (field->kind) {
    case GenSeamVar:
        return field->var->llvmvar;
    case GenSeamFlag:
        return field->var->llvmflag;
    case GenSeamTemp:
        return gen->temps[gen->tempbase + field->at].slot;
    case GenSeamAnswer:
    {
        ActorInfo *info = genlSplitActor(gen->fndcl);
        return genlStateField(gen, info, genlSplitState(gen), info->answer);
    }
    default:
        return gen->flights[gen->flightbase + field->at].slot;
    }
}

// A function a seam needs -- its second half, or its resume function --
// private to the object, its debug information the method's
static LLVMValueRef genlSeamFn(GenState *gen, char *symbol, LLVMTypeRef fntype, AwaitNode *node) {
    LLVMValueRef fn = LLVMAddFunction(gen->module, symbol, fntype);
    LLVMSetLinkage(fn, LLVMInternalLinkage);
    genlComdat(gen, fn);
    if (gen->opt->debuginfo) {
        char *fnname = &gen->fndcl->namesym->namestr;
        LLVMMetadataRef difile = genlDiFile(gen, (INode*)node);
        LLVMMetadataRef ditype = LLVMDIBuilderCreateSubroutineType(gen->dibuilder, difile, NULL, 0, 0);
        LLVMMetadataRef sp = LLVMDIBuilderCreateFunction(gen->dibuilder, difile,
            fnname, strlen(fnname), symbol, strlen(symbol),
            difile, node->linenbr, ditype, 1, 1, node->linenbr, LLVMDIFlagPrivate, 0);
        LLVMSetSubprogram(fn, sp);
    }
    return fn;
}

// Lay a seam out, the first time a half generates it: what its record holds,
// in the order the values would die, and its second half, declared; and,
// where it awaits a message, its resume function. 'nflights' values are in
// flight across it
static GenSeam *genlSeamLayout(GenState *gen, AwaitNode *node, uint32_t nflights) {
    GenSeam *seam = (GenSeam *)memAllocBlk(sizeof(GenSeam));
    GenSeamField *fields = NULL;
    uint32_t cnt = 0, max = 0;
    GenSeamField field;
    memset(&field, 0, sizeof(field));

    // The request's envelope a message returning a value answers, which no
    // author's value is: it travels with the continuation, to whichever half
    // returns the value
    if (genlSplitAnswers(gen->fndcl)) {
        field.kind = GenSeamAnswer;
        field.type = genlSplitActor(gen->fndcl)->answer->vtype;
        genlSeamField(&fields, &cnt, &max, &field);
    }
    memset(&field, 0, sizeof(field));

    // The values in flight across it, the newest first
    seam->nflights = nflights;
    for (uint32_t i = seam->nflights; i > 0; --i) {
        field.kind = GenSeamFlight;
        field.at = i - 1;
        field.type = gen->flights[gen->flightbase + i - 1].type;
        genlSeamField(&fields, &cnt, &max, &field);
    }
    memset(&field, 0, sizeof(field));
    // The temporaries waiting for their statement's end, the newest first: each
    // that does something as it dies, but a lock's guard, which gives its lock
    // back at the seam instead
    seam->ntemps = gen->tempcnt - gen->tempbase;
    for (uint32_t i = seam->ntemps; i > 0; --i) {
        GenTemp *entry = &gen->temps[gen->tempbase + i - 1];
        if (entry->held || !itypeNeedsFinal(entry->temp->vtype))
            continue;
        field.kind = GenSeamTemp;
        field.at = i - 1;
        field.temp = entry->temp;
        field.type = entry->temp->vtype;
        genlSeamField(&fields, &cnt, &max, &field);
    }
    memset(&field, 0, sizeof(field));
    // The variables, the last declared first: each holding its value that is
    // used after the seam or does something as it dies (flow's record, but for
    // 'self', which is lent afresh, and a lock's guard, given back). A variable
    // whose value differs by path brings its drop flag
    for (uint32_t i = node->nseamvars; i > 0; --i) {
        SeamVar *sv = &node->seamvars[i - 1];
        if (!genlSeamCarries(sv))
            continue;
        VarDclNode *carried = sv->var;
        // A match's binding by value names the matched value's own storage
        // (flowMatchInPlace), and the variable owning that value is what holds
        // and finalizes it: the record carries that storage once, as its owner
        // (flow's list counts the binding open whatever the owner's state is,
        // for the binding is tracked by no state of its own). A binding that
        // took the whole payload leaves its owner empty, which carries nothing
        if (flowMatchInPlace(carried)) {
            VarDclNode *owner = flowDropOwner(carried);
            SeamVar *osv = genlSeamOfVar(node, owner);
            if (osv != NULL && !(osv->flags & (SeamTemp | SeamGuard | SeamParm))) {
                if (!(osv->flags & SeamOpen) || genlSeamCarries(osv))
                    continue;
                // An owner that is open but neither used after the seam nor
                // dying with something to do, while the binding is, stands for
                // the binding: its storage is carried, once
                int have = 0;
                for (uint32_t f = 0; f < cnt; ++f)
                    have |= fields[f].kind == GenSeamVar && fields[f].var == owner;
                if (have)
                    continue;
                carried = owner;
            }
        }
        field.kind = GenSeamVar;
        field.var = carried;
        field.type = carried->vtype;
        genlSeamField(&fields, &cnt, &max, &field);
        if (carried->flowtempflags & VarDropFlag) {
            field.kind = GenSeamFlag;
            field.type = NULL;
            genlSeamField(&fields, &cnt, &max, &field);
        }
    }
    seam->fields = fields;
    seam->nfields = cnt;
    // A record parked in the pending table is off the stack, where a stack-scanning
    // collector's roots are: the actor's collector finds what it holds through
    // the record's trace function (below), which the table keeps with it
    int tracedfields = 0;
    for (uint32_t i = 0; awaitParks(node) && i < cnt; ++i) {
        if (fields[i].kind != GenSeamFlag && fields[i].type != NULL && itypeHoldsTraced(fields[i].type))
            tracedfields = 1;
    }

    // The second half: '<method>'<n>', private to the object
    FnDclNode *fnnode = gen->fndcl;
    size_t namelen;
    const char *method = LLVMGetValueName2(fnnode->llvmvar, &namelen);
    char symbol[2100];
    snprintf(symbol, sizeof(symbol), "%.*s'%u", (int)namelen, method, node->seamno);
    if (cnt > 0) {
        char recname[2120];
        snprintf(recname, sizeof(recname), "%s.record", symbol);
        LLVMTypeRef *ftypes = (LLVMTypeRef *)memAllocBlk(cnt * sizeof(LLVMTypeRef));
        for (uint32_t i = 0; i < cnt; ++i)
            ftypes[i] = genlSeamFieldType(gen, &fields[i]);
        seam->record = LLVMStructCreateNamed(gen->context, recname);
        LLVMStructSetBody(seam->record, ftypes, cnt, 0);
    }
    else
        seam->record = NULL;
    LLVMTypeRef parms[3];
    unsigned nparms = 0;
    parms[nparms++] = genlType(gen, genlSplitSelf(fnnode)->vtype);
    if (seam->record)
        parms[nparms++] = seam->record;
    // A step's second half is handed the reply's data, which the step reads
    if (node->step)
        parms[nparms++] = LLVMPointerTypeInContext(gen->context, 0);
    else if (genlSeamHasResult(node))
        parms[nparms++] = genlType(gen, node->vtype);
    INode *rettype = ((FnSigNode *)itypeGetTypeDcl(fnnode->vtype))->rettype;
    LLVMTypeRef halftype = LLVMFunctionType(genlType(gen, rettype), parms, nparms, 0);
    seam->half = genlSeamFn(gen, symbol, halftype, node);

    // Its resume function, '<method>'<n>.resume(state, [id,] data)': the id
    // only where the record is not empty, which it is the pending table's
    // key for (the actors package's resume and resumeId). And where the record
    // is parked there, its drop function, '<method>'<n>.drop(record)', which
    // the table calls if the actor dies with it parked
    seam->resume = NULL;
    seam->drop = NULL;
    seam->trace = NULL;
    if (awaitParks(node)) {
        char resumename[2120];
        snprintf(resumename, sizeof(resumename), "%s.resume", symbol);
        LLVMTypeRef ptr = LLVMPointerTypeInContext(gen->context, 0);
        LLVMTypeRef rparms[3] = {ptr, LLVMInt64TypeInContext(gen->context), ptr};
        if (seam->record == NULL)
            rparms[1] = ptr;
        LLVMTypeRef resumetype = LLVMFunctionType(LLVMVoidTypeInContext(gen->context), rparms, seam->record ? 3 : 2, 0);
        seam->resume = genlSeamFn(gen, resumename, resumetype, node);
        if (seam->record) {
            char dropname[2120];
            snprintf(dropname, sizeof(dropname), "%s.drop", symbol);
            LLVMTypeRef droptype = LLVMFunctionType(LLVMVoidTypeInContext(gen->context), &ptr, 1, 0);
            seam->drop = genlSeamFn(gen, dropname, droptype, node);
            // Where the record holds a traced reference, its trace function
            // '<method>'<n>.trace(record, mode)', which the actor's collector
            // calls on it between messages
            if (tracedfields) {
                char tracename[2120];
                snprintf(tracename, sizeof(tracename), "%s.trace", symbol);
                LLVMTypeRef tparms[2] = {ptr, LLVMInt32TypeInContext(gen->context)};
                LLVMTypeRef tracetype = LLVMFunctionType(LLVMVoidTypeInContext(gen->context), tparms, 2, 0);
                seam->trace = genlSeamFn(gen, tracename, tracetype, node);
            }
        }
    }
    return seam;
}

// Step 1 of a seam: every borrow ends there, and a lock's guard gives its lock
// back as its borrow ends -- a local's (VarSeamHeld) and a temporary's alike.
// Its flag says so after, for the scope's end the code after the seam reaches
static void genlSeamGiveBack(GenState *gen, AwaitNode *node) {
    for (uint32_t i = 0; i < node->nseamvars; ++i) {
        SeamVar *sv = &node->seamvars[i];
        if (!(sv->flags & SeamGuard) || (sv->flags & SeamTemp) || !(sv->flags & SeamOpen))
            continue;
        VarDclNode *var = sv->var;
        if (var->llvmflag == NULL) {
            errorUnreachable((INode *)var, "a lock's guard at a seam that was given no flag");
            return;
        }
        LLVMBasicBlockRef endblk = genlDropFlagIf(gen, var, DropFlagWhole);
        genlFinalizeAt(gen, var->llvmvar, var->vtype);
        genlDropFlagEnd(gen, endblk);
        genlDropFlagSet(gen, var, DropFlagEmpty);
    }
    LLVMTypeRef i8 = LLVMInt8TypeInContext(gen->context);
    for (uint32_t i = gen->tempcnt; i > gen->tempbase; --i) {
        GenTemp entry = gen->temps[i - 1];
        if (entry.held == NULL)
            continue;
        genlTempRelease(gen, &entry);
        LLVMBuildStore(gen->builder, LLVMConstInt(i8, 0, 0), entry.held);
    }
}

// The record, each value moved into it: nothing in this half touches the
// places it was read from again
static LLVMValueRef genlSeamRecord(GenState *gen, GenSeam *seam) {
    LLVMValueRef record = LLVMGetUndef(seam->record);
    for (uint32_t i = 0; i < seam->nfields; ++i) {
        GenSeamField *field = &seam->fields[i];
        LLVMTypeRef type = genlSeamFieldType(gen, field);
        LLVMValueRef at = genlSeamFieldAt(gen, field);
        LLVMValueRef val = LLVMBuildLoad2(gen->builder, type, at, "tosave");
        record = LLVMBuildInsertValue(gen->builder, record, val, i, "record");
        // The Answer slot is the state's: left empty, the envelope gone with
        // the continuation, so that the dispatcher sees the method parked
        if (field->kind == GenSeamAnswer)
            LLVMBuildStore(gen->builder, LLVMConstNull(type), at);
    }
    return record;
}

// The envelope of the request a message 'await' sends, the last argument of
// the handle's method that sends it awaited. The seam is laid out here, as
// the record's id is needed in the request before the seam is reached: what
// is in flight across it are the values in flight as its 'await' began, and
// its temporaries are all made by now. A record that is not empty gets a
// slot in the pending table, its id; the envelope's reply node names the
// seam's resume function and that id (the actor's generated reply' and
// replyid' functions). The reply comes only once this method has returned to
// the dispatcher, which runs its actor's messages one at a time, so the
// record is in its slot by then
static LLVMValueRef genlSeamReply(GenState *gen, AwaitNode *await, GenSeam *seam);
static void genlSeamResumeHere(GenState *gen, GenSeam *seam, LLVMBasicBlockRef resume);
static LLVMValueRef genlFutureOpen(GenState *gen, AwaitNode *node, LLVMValueRef fut);
static LLVMValueRef genlTruth(GenState *gen, LLVMValueRef b);

// ---- An async generator's steps ----------------------------------------------
//
// 'await g.next()' hands the step a wake, and an 'await' in the step's body
// makes its envelope from it, so that the reply wakes the walker's seam and
// not the generator, which no dispatcher knows. The walker's seam is a loop:
// the step is taken; where the body waits for an answer, the step says so in
// the wake, and the walker parks its record, the generator in it; the seam's
// second half takes the step again with the reply's data in the wake, and
// parks again as often as the body waits. In another async generator's body
// the same loop hands on the wake it was handed, and where the inner one
// waits, the outer is left at this seam, as at an 'await' of its own.

// The wake's fields
enum {
    WakeState,      // The walking actor's state
    WakePending,    // Its pending table
    WakeRun,        // Its seam's resume function
    WakeMake,       // Its actor's function making an envelope naming a record
    WakeSize,       // Its record: its size, drop and trace functions
    WakeDrop,
    WakeTrace,
    WakeId,         // The slot in the pending table the step's await reserved
    WakeData,       // The reply's data, when the step is taken again
    WakeWaiting,    // The step is waiting for an answer, and has no value
    WakeCount
};

static LLVMTypeRef genlWakeType(GenState *gen) {
    LLVMTypeRef ptr = LLVMPointerTypeInContext(gen->context, 0);
    LLVMTypeRef usize = genlUsize(gen);
    LLVMTypeRef fields[WakeCount] = {ptr, ptr, ptr, ptr, usize, ptr, ptr,
        LLVMInt64TypeInContext(gen->context), ptr, LLVMInt8TypeInContext(gen->context)};
    return LLVMStructTypeInContext(gen->context, fields, WakeCount, 0);
}

static LLVMValueRef genlWakeAt(GenState *gen, LLVMValueRef wake, int field) {
    return LLVMBuildStructGEP2(gen->builder, genlWakeType(gen), wake, field, "wakefield");
}

static LLVMValueRef genlWakeLoad(GenState *gen, LLVMValueRef wake, int field) {
    return LLVMBuildLoad2(gen->builder, LLVMStructGetTypeAtIndex(genlWakeType(gen), field),
        genlWakeAt(gen, wake, field), "woken");
}

static void genlWakeStore(GenState *gen, LLVMValueRef wake, int field, LLVMValueRef val) {
    LLVMBuildStore(gen->builder, val, genlWakeAt(gen, wake, field));
}

// The wake a step is handed, the last argument of its call: in a generator,
// the one it was handed; in a behaviour, one made for this seam
static LLVMValueRef genlStepWake(GenState *gen, AwaitNode *await) {
    if (gen->genstep)
        return gen->stepwake = gen->genwake;
    if (gen->seams == NULL || await->seamno == 0 || await->seamno == UINT32_MAX) {
        errorUnreachable((INode *)await, "a generator's step taken where no seam is split");
        return NULL;
    }
    GenSeam *seam = await->genseam;
    if (seam == NULL)
        seam = await->genseam = genlSeamLayout(gen, await, gen->awaitflights - gen->flightbase);
    if (seam->record == NULL) {
        errorUnreachable((INode *)await, "a generator's step whose seam keeps no generator");
        return NULL;
    }
    ActorInfo *info = genlSplitActor(gen->fndcl);
    LLVMValueRef st = genlSplitState(gen);
    LLVMTypeRef ptr = LLVMPointerTypeInContext(gen->context, 0);
    if (info->replyidfn->llvmvar == NULL)
        genlGloFnName(gen, info->replyidfn);
    LLVMValueRef wake = genlAlloca(gen, genlWakeType(gen), "stepwake");
    genlWakeStore(gen, wake, WakeState, st);
    genlWakeStore(gen, wake, WakePending, genlStateField(gen, info, st, info->pending));
    genlWakeStore(gen, wake, WakeRun, seam->resume);
    genlWakeStore(gen, wake, WakeMake, info->replyidfn->llvmvar);
    genlWakeStore(gen, wake, WakeSize, LLVMConstInt(genlUsize(gen), LLVMABISizeOfType(gen->datalayout, seam->record), 0));
    genlWakeStore(gen, wake, WakeDrop, seam->drop);
    genlWakeStore(gen, wake, WakeTrace, seam->trace ? seam->trace : LLVMConstNull(ptr));
    genlWakeStore(gen, wake, WakeId, LLVMConstInt(LLVMInt64TypeInContext(gen->context), 0, 0));
    genlWakeStore(gen, wake, WakeData, gen->restep == await
        ? LLVMBuildLoad2(gen->builder, ptr, gen->restepdata, "replydata") : LLVMConstNull(ptr));
    genlWakeStore(gen, wake, WakeWaiting, LLVMConstInt(LLVMInt8TypeInContext(gen->context), 0, 0));
    return gen->stepwake = wake;
}

// The size and alignment of what a seam's reply carries
static void genlReplyShape(GenState *gen, AwaitNode *await, LLVMValueRef *size, LLVMValueRef *align) {
    // A future's waiter is the reply's data: the future's reference, the next
    // waiter, the actor awaiting and the node (the actors package's Waiter)
    LLVMTypeRef ptr = LLVMPointerTypeInContext(gen->context, 0);
    LLVMTypeRef waiter[4] = {ptr, ptr, ptr, ptr};
    LLVMTypeRef rtype = await->future ? LLVMStructTypeInContext(gen->context, waiter, 4, 0) : genlType(gen, await->vtype);
    *size = LLVMConstInt(genlUsize(gen), LLVMABISizeOfType(gen->datalayout, rtype), 0);
    *align = LLVMConstInt(genlUsize(gen), LLVMABIAlignmentOfType(gen->datalayout, rtype), 0);
}

// The envelope of the reply an async generator's own 'await' waits for: a slot
// reserved for the walker's record, and the walker's actor's envelope naming
// the walker's resume function and that slot
static LLVMValueRef genlGenReply(GenState *gen, AwaitNode *await) {
    LLVMValueRef wake = gen->genwake;
    LLVMValueRef rargs[4] = {genlWakeLoad(gen, wake, WakePending), genlWakeLoad(gen, wake, WakeSize),
        genlWakeLoad(gen, wake, WakeDrop), genlWakeLoad(gen, wake, WakeTrace)};
    LLVMValueRef id = genlCallFn(gen, actorRuntime[ActorRtParkReserve], rargs, 4, "id");
    genlWakeStore(gen, wake, WakeId, id);
    LLVMValueRef size, align;
    genlReplyShape(gen, await, &size, &align);
    // The envelope's type is that startAwait takes
    FnDclNode *start = actorRuntime[ActorRtStartAwait];
    if (start->llvmvar == NULL)
        genlGloFnName(gen, start);
    LLVMTypeRef startparms[2];
    LLVMGetParamTypes(LLVMGlobalGetValueType(start->llvmvar), startparms);
    LLVMTypeRef ptr = LLVMPointerTypeInContext(gen->context, 0);
    LLVMTypeRef usize = genlUsize(gen);
    LLVMTypeRef mparms[5] = {ptr, ptr, LLVMInt64TypeInContext(gen->context), usize, usize};
    LLVMTypeRef maketype = LLVMFunctionType(startparms[1], mparms, 5, 0);
    LLVMValueRef margs[5] = {genlWakeLoad(gen, wake, WakeState), genlWakeLoad(gen, wake, WakeRun), id, size, align};
    return LLVMBuildCall2(gen->builder, maketype, genlWakeLoad(gen, wake, WakeMake), margs, 5, "reply");
}

// An 'await' in an async generator's body: a seam of its own state machine
static LLVMValueRef genlGenAwait(GenState *gen, AwaitNode *node) {
    LLVMValueRef value = genlExpr(gen, node->exp);
    if (node->seamno == 0) {
        errorUnreachable((INode *)node, "an 'await' in a generator given no state");
        return NULL;
    }
    if (gen->tempcnt != gen->tempbase) {
        errorMsgNode((INode *)node, ErrorGenFrame,
            "An 'await' here would leave a temporary of the statement still to be dropped while the generator waits, which its frame does not keep. Bind the value that made the temporary to a variable before the statement.");
        return LLVMGetUndef(gen->emptyStructType);
    }
    int hasresult = genlSeamHasResult(node);
    LLVMTypeRef ptr = LLVMPointerTypeInContext(gen->context, 0);
    LLVMValueRef slot = hasresult ? genlAlloca(gen, genlType(gen, node->vtype), "awaited") : NULL;
    LLVMValueRef fut = NULL;
    LLVMBasicBlockRef park = genlInsertBlock(gen, "genpark");
    LLVMBasicBlockRef cont = genlInsertBlock(gen, "genawaited");
    LLVMMoveBasicBlockBefore(park, cont);

    if (node->future) {
        // It has its ending already, or gets it while the envelope is parked
        // on it: opened here, and the body goes on
        fut = genlAlloca(gen, genlType(gen, node->future), "future");
        LLVMBuildStore(gen->builder, value, fut);
        LLVMBasicBlockRef arrived = genlInsertBlock(gen, "arrived");
        LLVMBasicBlockRef pending = genlInsertBlock(gen, "pending");
        LLVMBasicBlockRef notparked = genlInsertBlock(gen, "notparked");
        LLVMValueRef ready = genlCallFn(gen, actorRuntime[ActorRtFutureReady], &fut, 1, "ready");
        LLVMBuildCondBr(gen->builder, genlTruth(gen, ready), arrived, pending);
        LLVMPositionBuilderAtEnd(gen->builder, pending);
        LLVMValueRef reply = genlGenReply(gen, node);
        LLVMValueRef rargs[2] = {fut, reply};
        LLVMValueRef parked = genlCallFn(gen, actorRuntime[ActorRtFutureRegister], rargs, 2, "parked");
        LLVMBuildCondBr(gen->builder, genlTruth(gen, parked), park, notparked);
        LLVMPositionBuilderAtEnd(gen->builder, notparked);
        LLVMValueRef uargs[2] = {genlWakeLoad(gen, gen->genwake, WakePending), genlWakeLoad(gen, gen->genwake, WakeId)};
        LLVMValueRef block = genlCallFn(gen, actorRuntime[ActorRtUnpark], uargs, 2, "block");
        genlCallFn(gen, actorRuntime[ActorRtRecordFree], &block, 1, "");
        LLVMBuildBr(gen->builder, arrived);
        LLVMPositionBuilderAtEnd(gen->builder, arrived);
        LLVMValueRef opened = genlFutureOpen(gen, node, fut);
        if (hasresult)
            LLVMBuildStore(gen->builder, opened, slot);
        LLVMBuildBr(gen->builder, cont);
    }
    else {
        if (node->awaitable) {
            LLVMValueRef reply = genlGenReply(gen, node);
            LLVMValueRef awaitable = genlAlloca(gen, genlType(gen, node->awaitable), "awaitable");
            LLVMBuildStore(gen->builder, value, awaitable);
            LLVMValueRef sargs[2] = {awaitable, reply};
            genlCallFn(gen, actorRuntime[ActorRtStartAwait], sargs, 2, "");
        }
        LLVMBuildBr(gen->builder, park);
    }

    // Left to wait: the wake says so, and the call gives None, which no one reads
    LLVMPositionBuilderAtEnd(gen->builder, park);
    genlWakeStore(gen, gen->genwake, WakeWaiting, LLVMConstInt(LLVMInt8TypeInContext(gen->context), 1, 0));
    LLVMBasicBlockRef resume = genlGenSuspend(gen, node->seamvars, node->nseamvars, node->seamno, genlGenNoneValue(gen));

    // Taken again: the value is in the reply's data
    LLVMPositionBuilderAtEnd(gen->builder, resume);
    if (hasresult) {
        LLVMValueRef data = LLVMBuildLoad2(gen->builder, ptr, genlWakeAt(gen, gen->genwake, WakeData), "replydata");
        LLVMValueRef got = node->future ? genlFutureOpen(gen, node, data)
            : LLVMBuildLoad2(gen->builder, genlType(gen, node->vtype), data, "returned");
        LLVMBuildStore(gen->builder, got, slot);
    }
    else if (node->future)
        genlFutureOpen(gen, node, LLVMBuildLoad2(gen->builder, ptr, genlWakeAt(gen, gen->genwake, WakeData), "replydata"));
    LLVMBuildBr(gen->builder, cont);

    LLVMPositionBuilderAtEnd(gen->builder, cont);
    return hasresult ? LLVMBuildLoad2(gen->builder, genlType(gen, node->vtype), slot, "awaited")
        : LLVMGetUndef(gen->emptyStructType);
}

// 'await g.next()', in a behaviour or an async generator's body
static LLVMValueRef genlStepAwait(GenState *gen, AwaitNode *node) {
    int ingen = gen->genstep != NULL;
    if (!ingen && (gen->seams == NULL || node->seamno == 0 || node->seamno == UINT32_MAX)) {
        errorUnreachable((INode *)node, "an 'await' generated in a method that is not split");
        return NULL;
    }
    LLVMTypeRef ptr = LLVMPointerTypeInContext(gen->context, 0);
    LLVMTypeRef i8 = LLVMInt8TypeInContext(gen->context);
    uint32_t svflights = gen->awaitflights;
    gen->awaitflights = gen->flightcnt;
    LLVMValueRef value = genlExpr(gen, node->exp);
    LLVMValueRef wake = gen->stepwake;
    gen->awaitflights = svflights;
    if (ingen && gen->tempcnt != gen->tempbase) {
        errorMsgNode((INode *)node, ErrorGenFrame,
            "An 'await' here would leave a temporary of the statement still to be dropped while the generator waits, which its frame does not keep. Bind the value that made the temporary to a variable before the statement.");
        return LLVMGetUndef(gen->emptyStructType);
    }
    LLVMValueRef slot = genlAlloca(gen, genlType(gen, node->vtype), "stepped");
    LLVMValueRef data = genlAlloca(gen, ptr, "stepdata");
    LLVMBuildStore(gen->builder, value, slot);
    LLVMBasicBlockRef check = genlInsertBlock(gen, "stepcheck");
    LLVMBasicBlockRef park = genlInsertBlock(gen, "steppark");
    LLVMBasicBlockRef done = genlInsertBlock(gen, "stepdone");
    LLVMBasicBlockRef again = genlInsertBlock(gen, "stepagain");
    LLVMMoveBasicBlockBefore(check, done);
    LLVMMoveBasicBlockBefore(park, done);
    LLVMMoveBasicBlockBefore(again, done);
    LLVMBuildBr(gen->builder, check);

    // Whether the step has its value, or waits
    LLVMPositionBuilderAtEnd(gen->builder, check);
    if (!ingen)
        genlSeamGiveBack(gen, node);
    LLVMValueRef waiting = genlWakeLoad(gen, wake, WakeWaiting);
    LLVMBuildCondBr(gen->builder, LLVMBuildICmp(gen->builder, LLVMIntNE, waiting, LLVMConstInt(i8, 0, 0), "waits"), park, done);

    // It waits: the walker parks, or the generator is left at this seam
    LLVMPositionBuilderAtEnd(gen->builder, park);
    GenSeam *seam = node->genseam;
    if (ingen) {
        // (the wake is the one this call was handed, and says so already)
        LLVMBasicBlockRef resume = genlGenSuspend(gen, node->seamvars, node->nseamvars, node->seamno, genlGenNoneValue(gen));
        LLVMPositionBuilderAtEnd(gen->builder, resume);
        LLVMBuildStore(gen->builder, LLVMBuildLoad2(gen->builder, ptr, genlWakeAt(gen, gen->genwake, WakeData), "replydata"), data);
        LLVMBuildBr(gen->builder, again);
    }
    else {
        ActorInfo *info = genlSplitActor(gen->fndcl);
        LLVMValueRef record = genlSeamRecord(gen, seam);
        LLVMValueRef pargs[2] = {genlStateField(gen, info, genlSplitState(gen), info->pending), genlWakeLoad(gen, wake, WakeId)};
        LLVMValueRef block = genlCallFn(gen, actorRuntime[ActorRtParked], pargs, 2, "parked");
        LLVMBuildStore(gen->builder, record, block);
        INode *rettype = ((FnSigNode *)itypeGetTypeDcl(gen->fndcl->vtype))->rettype;
        genlFnDclReturn(gen, gen->fndcl, LLVMGetUndef(genlType(gen, rettype)));
        // Where the seam's second half enters: the record's values back where
        // they were, the reply's data in its slot, and the step taken again
        LLVMPositionBuilderAtEnd(gen->builder, again);
        if (gen->resumeat == node) {
            genlSeamResumeHere(gen, seam, again);
            gen->resumeslot = data;
        }
    }

    // The step again: its receiver reached again and nothing else made, since
    // the body is mid-way and reads no argument
    LLVMPositionBuilderAtEnd(gen->builder, again);
    AwaitNode *svrestep = gen->restep;
    LLVMValueRef svrestepdata = gen->restepdata;
    gen->restep = node;
    gen->restepdata = data;
    gen->awaitflights = gen->flightcnt;
    LLVMValueRef value2 = genlExpr(gen, node->exp);
    gen->awaitflights = svflights;
    gen->restep = svrestep;
    gen->restepdata = svrestepdata;
    // (a generator's wake carries the reply's data already)
    wake = gen->stepwake;
    LLVMBuildStore(gen->builder, value2, slot);
    if (ingen)
        LLVMBuildBr(gen->builder, check);
    else {
        // The behaviour's wake is a new one: its own check, parking as above
        LLVMValueRef waits = genlWakeLoad(gen, wake, WakeWaiting);
        LLVMBasicBlockRef repark = genlInsertBlock(gen, "steprepark");
        LLVMMoveBasicBlockBefore(repark, done);
        LLVMBuildCondBr(gen->builder, LLVMBuildICmp(gen->builder, LLVMIntNE, waits, LLVMConstInt(i8, 0, 0), "waits"), repark, done);
        LLVMPositionBuilderAtEnd(gen->builder, repark);
        ActorInfo *info = genlSplitActor(gen->fndcl);
        LLVMValueRef record = genlSeamRecord(gen, seam);
        LLVMValueRef pargs[2] = {genlStateField(gen, info, genlSplitState(gen), info->pending), genlWakeLoad(gen, wake, WakeId)};
        LLVMValueRef block = genlCallFn(gen, actorRuntime[ActorRtParked], pargs, 2, "parked");
        LLVMBuildStore(gen->builder, record, block);
        INode *rettype = ((FnSigNode *)itypeGetTypeDcl(gen->fndcl->vtype))->rettype;
        genlFnDclReturn(gen, gen->fndcl, LLVMGetUndef(genlType(gen, rettype)));
    }

    LLVMPositionBuilderAtEnd(gen->builder, done);
    return LLVMBuildLoad2(gen->builder, genlType(gen, node->vtype), slot, "stepped");
}

LLVMValueRef genlAwaitReply(GenState *gen, AwaitReplyNode *node) {
    AwaitNode *await = node->await;
    if (await->step)
        return genlStepWake(gen, await);
    if (gen->genstep && await->message)
        return genlGenReply(gen, await);
    if (gen->seams == NULL || await->seamno == 0 || await->seamno == UINT32_MAX || await->message == NULL) {
        errorUnreachable((INode *)node, "a request's envelope generated where no message seam is split");
        return NULL;
    }
    GenSeam *seam = await->genseam;
    if (seam == NULL)
        seam = await->genseam = genlSeamLayout(gen, await, gen->awaitflights - gen->flightbase);
    return genlSeamReply(gen, await, seam);
}

// The envelope of the reply a seam waits for, its seam laid out: where the
// record is not empty, a slot in the pending table, whose id, in
// gen->awaitid, its resume message names
static LLVMValueRef genlSeamReply(GenState *gen, AwaitNode *await, GenSeam *seam) {
    ActorInfo *info = genlSplitActor(gen->fndcl);
    LLVMValueRef st = genlSplitState(gen);
    LLVMTypeRef usize = genlUsize(gen);
    // A future's waiter is the reply's data: the future's reference, the next
    // waiter, the actor awaiting and the node (the actors package's Waiter)
    LLVMTypeRef ptr = LLVMPointerTypeInContext(gen->context, 0);
    LLVMTypeRef waiter[4] = {ptr, ptr, ptr, ptr};
    LLVMTypeRef rtype = await->future ? LLVMStructTypeInContext(gen->context, waiter, 4, 0) : genlType(gen, await->vtype);
    LLVMValueRef size = LLVMConstInt(usize, LLVMABISizeOfType(gen->datalayout, rtype), 0);
    LLVMValueRef align = LLVMConstInt(usize, LLVMABIAlignmentOfType(gen->datalayout, rtype), 0);
    LLVMValueRef args[5];
    unsigned nargs = 0;
    args[nargs++] = st;
    args[nargs++] = seam->resume;
    if (seam->record) {
        LLVMValueRef rargs[4];
        rargs[0] = genlStateField(gen, info, st, info->pending);
        rargs[1] = LLVMConstInt(usize, LLVMABISizeOfType(gen->datalayout, seam->record), 0);
        rargs[2] = seam->drop;
        rargs[3] = seam->trace ? seam->trace : LLVMConstNull(ptr);
        gen->awaitid = genlCallFn(gen, actorRuntime[ActorRtParkReserve], rargs, 4, "id");
        args[nargs++] = gen->awaitid;
    }
    args[nargs++] = size;
    args[nargs++] = align;
    return genlCallFn(gen, seam->record ? info->replyidfn : info->replyfn, args, nargs, "reply");
}

// The half being generated is the second half of this seam, which enters at
// 'resume': where each of the record's values goes, but the Answer slot's,
// which the entry finds itself, and the flags of the locks given back
static void genlSeamResumeHere(GenState *gen, GenSeam *seam, LLVMBasicBlockRef resume) {
    gen->resumeblk = resume;
    gen->resumedest = (LLVMValueRef *)memAllocBlk((seam->nfields ? seam->nfields : 1) * sizeof(LLVMValueRef));
    for (uint32_t i = 0; i < seam->nfields; ++i)
        gen->resumedest[i] = seam->fields[i].kind == GenSeamAnswer ? NULL : genlSeamFieldAt(gen, &seam->fields[i]);
    gen->resumeheldcnt = 0;
    gen->resumeheld = (LLVMValueRef *)memAllocBlk((seam->ntemps ? seam->ntemps : 1) * sizeof(LLVMValueRef));
    for (uint32_t i = gen->tempbase; i < gen->tempcnt; ++i) {
        if (gen->temps[i].held)
            gen->resumeheld[gen->resumeheldcnt++] = gen->temps[i].held;
    }
}

// The value of the future lying at 'fut', which has its ending, opened out of
// it by the 'await' that took it: where it lies (a panic there, at the
// 'await''s line, if it never arrived); read out of the future, a move value
// taken, so that the future does not finalize it again, a copied one counted
// again where it holds counted references; and the future's reference, which
// the 'await' took, let go
static LLVMValueRef genlFutureOpen(GenState *gen, AwaitNode *node, LLVMValueRef fut) {
    size_t len;
    char *file = genlSrcFileName((INode *)node, &len);
    LLVMValueRef oargs[3] = {fut, genlSrcFileSlice(gen, file, len),
        LLVMConstInt(LLVMInt32TypeInContext(gen->context), node->linenbr, 0)};
    LLVMValueRef at = genlCallFn(gen, actorRuntime[ActorRtFutureOpen], oargs, 3, "valueat");
    LLVMValueRef value = LLVMBuildLoad2(gen->builder, genlType(gen, node->vtype), at, "opened");
    if (itypeIsMove(node->vtype))
        genlCallFn(gen, actorRuntime[ActorRtFutureTaken], &fut, 1, "");
    else
        genlAliasHeld(gen, at, node->vtype, 1);
    genlFinalizeAt(gen, fut, node->future);
    return value;
}

// A bool a runtime function answered, as a branch's condition
static LLVMValueRef genlTruth(GenState *gen, LLVMValueRef b) {
    return LLVMBuildICmp(gen->builder, LLVMIntNE, b, LLVMConstInt(LLVMTypeOf(b), 0, 0), "");
}

// A seam awaiting a future, 'value', laid out as 'seam'. Every borrow ends and
// every lock is given back first, whichever way the behaviour goes on. If the
// future has its ending already, the behaviour goes on at once: no record, no
// envelope, no return to the dispatcher, the value opened out of it and the
// rest of the behaviour run where it stands. Otherwise the envelope is made,
// as a request's is, and handed to the future with the future's reference,
// to park on it; seeing it arrive meanwhile is the same case, so that the
// envelope is dropped, the slot reserved for the record given back, and the
// behaviour goes on at once again. Parked, the record moves into its slot and
// the method returns to the dispatcher; the future pushes the envelope's node
// when it has its ending, and the seam's resume function opens it
// (genlSeamResume). The value awaited waits in a slot of its own, which the
// second half's entry fills from its parameter
static LLVMValueRef genlAwaitFuture(GenState *gen, AwaitNode *node, GenSeam *seam, LLVMValueRef value, LLVMValueRef svid) {
    // 1, 2: every borrow ends, a lock's guard giving its lock back
    genlSeamGiveBack(gen, node);
    LLVMValueRef fut = genlAlloca(gen, genlType(gen, node->future), "future");
    LLVMBuildStore(gen->builder, value, fut);
    LLVMValueRef awaited = genlAlloca(gen, genlType(gen, node->vtype), "awaited");
    LLVMBasicBlockRef arrived = genlInsertBlock(gen, "arrived");
    LLVMBasicBlockRef pending = genlInsertBlock(gen, "pending");
    LLVMMoveBasicBlockBefore(pending, arrived);
    LLVMValueRef ready = genlCallFn(gen, actorRuntime[ActorRtFutureReady], &fut, 1, "ready");
    LLVMBuildCondBr(gen->builder, genlTruth(gen, ready), arrived, pending);

    // Pending: park on it, unless it arrives meanwhile
    LLVMPositionBuilderAtEnd(gen->builder, pending);
    gen->awaitid = NULL;
    LLVMValueRef reply = genlSeamReply(gen, node, seam);
    LLVMValueRef id = gen->awaitid;
    gen->awaitid = svid;
    LLVMValueRef rargs[2] = {fut, reply};
    LLVMValueRef parked = genlCallFn(gen, actorRuntime[ActorRtFutureRegister], rargs, 2, "parked");
    LLVMBasicBlockRef park = genlInsertBlock(gen, "park");
    LLVMBasicBlockRef notparked = genlInsertBlock(gen, "notparked");
    LLVMMoveBasicBlockBefore(park, arrived);
    LLVMMoveBasicBlockBefore(notparked, arrived);
    LLVMBuildCondBr(gen->builder, genlTruth(gen, parked), park, notparked);

    // It arrived while registering: the slot reserved for the record given
    // back, its block freed with nothing in it
    LLVMPositionBuilderAtEnd(gen->builder, notparked);
    ActorInfo *info = genlSplitActor(gen->fndcl);
    if (seam->record) {
        LLVMValueRef uargs[2] = {genlStateField(gen, info, genlSplitState(gen), info->pending), id};
        LLVMValueRef block = genlCallFn(gen, actorRuntime[ActorRtUnpark], uargs, 2, "block");
        genlCallFn(gen, actorRuntime[ActorRtRecordFree], &block, 1, "");
    }
    LLVMBuildBr(gen->builder, arrived);

    // Parked: 3, the record, every value still held moved into its slot; 5,
    // the return to the dispatcher, with no value
    LLVMPositionBuilderAtEnd(gen->builder, park);
    if (seam->record) {
        LLVMValueRef record = genlSeamRecord(gen, seam);
        LLVMValueRef pargs[2] = {genlStateField(gen, info, genlSplitState(gen), info->pending), id};
        LLVMValueRef block = genlCallFn(gen, actorRuntime[ActorRtParked], pargs, 2, "parked");
        LLVMBuildStore(gen->builder, record, block);
    }
    INode *rettype = ((FnSigNode *)itypeGetTypeDcl(gen->fndcl->vtype))->rettype;
    genlFnDclReturn(gen, gen->fndcl, LLVMGetUndef(genlType(gen, rettype)));

    // It has its ending: opened here, and the behaviour goes on
    LLVMPositionBuilderAtEnd(gen->builder, arrived);
    LLVMBuildStore(gen->builder, genlFutureOpen(gen, node, fut), awaited);
    LLVMBasicBlockRef resume = genlInsertBlock(gen, "resume");
    LLVMBuildBr(gen->builder, resume);
    LLVMPositionBuilderAtEnd(gen->builder, resume);
    if (gen->resumeat == node) {
        genlSeamResumeHere(gen, seam, resume);
        gen->resumeslot = awaited;
    }
    return LLVMBuildLoad2(gen->builder, genlType(gen, node->vtype), awaited, "awaited");
}

LLVMValueRef genlAwait(GenState *gen, AwaitNode *node) {
    if (node->step)
        return genlStepAwait(gen, node);
    if (gen->genstep)
        return genlGenAwait(gen, node);
    // What is awaited runs before the seam
    uint32_t svflights = gen->awaitflights;
    LLVMValueRef svid = gen->awaitid;
    gen->awaitflights = gen->flightcnt;
    gen->awaitid = NULL;
    LLVMValueRef value = genlExpr(gen, node->exp);
    LLVMValueRef id = gen->awaitid;
    gen->awaitflights = svflights;
    gen->awaitid = svid;
    if (gen->seams == NULL || node->seamno == 0 || node->seamno == UINT32_MAX) {
        errorUnreachable((INode *)node, "an 'await' generated in a method that is not split");
        return NULL;
    }
    GenSeam *seam = node->genseam;
    if (seam == NULL)
        seam = node->genseam = genlSeamLayout(gen, node, gen->flightcnt - gen->flightbase);
    else if (seam->ntemps != gen->tempcnt - gen->tempbase || seam->nflights != gen->flightcnt - gen->flightbase) {
        errorUnreachable((INode *)node, "a seam generated in two halves, or laid out by its envelope, with different temporaries or values in flight");
        return NULL;
    }
    int hasresult = genlSeamHasResult(node);
    if (node->future)
        return genlAwaitFuture(gen, node, seam, value, svid);

    // An operation is started now, its value made: handed the envelope of the
    // reply its answer comes back in, which names a slot for the record, as a
    // message's request does. The Awaitable is moved into a slot of its own
    // for the actors package's startAwait, and nothing of it is finalized
    if (node->awaitable) {
        gen->awaitid = NULL;
        LLVMValueRef reply = genlSeamReply(gen, node, seam);
        id = gen->awaitid;
        gen->awaitid = svid;
        LLVMValueRef slot = genlAlloca(gen, genlType(gen, node->awaitable), "awaitable");
        LLVMBuildStore(gen->builder, value, slot);
        LLVMValueRef sargs[2] = {slot, reply};
        genlCallFn(gen, actorRuntime[ActorRtStartAwait], sargs, 2, "");
    }

    // 1, 2: every borrow ends, a lock's guard giving its lock back; what the
    // ended borrows froze is free (nothing at run time)
    genlSeamGiveBack(gen, node);
    // 3: the record, every value still held moved in. 4: what is left is
    // nothing that does anything as it dies, so nothing is dropped
    LLVMValueRef record = seam->record ? genlSeamRecord(gen, seam) : NULL;

    // The end of a parallel each: the record parks in the pending table as a
    // reply's would, and the loop is noted for the runtime, which begins it when
    // this method has returned to the dispatcher and, when its last piece has
    // finished, calls the seam's resume function with the record's id
    if (node->par) {
        GenParSeam *loop = node->genpar;
        if (loop == NULL) {
            errorUnreachable((INode *)node, "the end of a parallel each generated where its loop was not");
            return NULL;
        }
        LLVMTypeRef i64 = LLVMInt64TypeInContext(gen->context);
        LLVMTypeRef ptr = LLVMPointerTypeInContext(gen->context, 0);
        LLVMValueRef parid = LLVMConstInt(i64, 0, 0);
        if (record) {
            ActorInfo *info = genlSplitActor(gen->fndcl);
            LLVMValueRef rargs[4];
            rargs[0] = genlStateField(gen, info, genlSplitState(gen), info->pending);
            rargs[1] = LLVMConstInt(genlUsize(gen), LLVMABISizeOfType(gen->datalayout, seam->record), 0);
            rargs[2] = seam->drop;
            rargs[3] = seam->trace ? seam->trace : LLVMConstNull(ptr);
            parid = genlCallFn(gen, actorRuntime[ActorRtParkReserve], rargs, 4, "id");
            LLVMValueRef pargs[2] = {rargs[0], parid};
            LLVMValueRef block = genlCallFn(gen, actorRuntime[ActorRtParked], pargs, 2, "parked");
            LLVMBuildStore(gen->builder, record, block);
        }
        LLVMValueRef sargs[7];
        sargs[0] = loop->lo;
        sargs[1] = loop->hi;
        sargs[2] = loop->piece;
        sargs[3] = loop->caps ? loop->caps : LLVMConstNull(ptr);
        sargs[4] = seam->resume;
        sargs[5] = parid;
        sargs[6] = LLVMConstInt(genlType(gen, (INode*)boolType), record ? 1 : 0, 0);
        genlCallFn(gen, actorRuntime[ActorRtParSeam], sargs, 7, "");
    }
    // 5: the return to the dispatcher. Awaiting a message, the record is
    // parked in the block its slot in the pending table holds, and the method
    // returns no value: a seam took the envelope it answers, if it answers
    // one. Under '--await-direct', the record is first handed straight to the
    // second half, with what was awaited as the result, and what the second
    // half returns is returned
    INode *rettype = ((FnSigNode *)itypeGetTypeDcl(gen->fndcl->vtype))->rettype;
    LLVMValueRef retval = LLVMGetUndef(genlType(gen, rettype));
    if (node->par) {
        // (the record is parked already)
    }
    else if (node->message || node->awaitable) {
        if (record) {
            if (id == NULL) {
                errorUnreachable((INode *)node, "a message seam with a record whose envelope reserved no slot");
                return NULL;
            }
            ActorInfo *info = genlSplitActor(gen->fndcl);
            LLVMValueRef pargs[2] = {genlStateField(gen, info, genlSplitState(gen), info->pending), id};
            LLVMValueRef block = genlCallFn(gen, actorRuntime[ActorRtParked], pargs, 2, "parked");
            LLVMBuildStore(gen->builder, record, block);
        }
    }
    else {
        LLVMValueRef args[3];
        unsigned nargs = 0;
        args[nargs++] = genlSplitState(gen);
        if (record)
            args[nargs++] = record;
        if (hasresult)
            args[nargs++] = value;
        LLVMValueRef ret = LLVMBuildCall2(gen->builder, LLVMGlobalGetValueType(seam->half), seam->half, args, nargs, "");
        if (itypeGetTypeDcl(rettype)->tag != VoidTag)
            retval = ret;
    }
    genlFnDclReturn(gen, gen->fndcl, retval);

    // What follows the seam: reached only in its second half, which enters here
    LLVMBasicBlockRef resume = genlInsertBlock(gen, "resume");
    LLVMPositionBuilderAtEnd(gen->builder, resume);
    if (gen->resumeat != node)
        return hasresult ? LLVMGetPoison(genlType(gen, node->vtype)) : LLVMGetUndef(gen->emptyStructType);
    genlSeamResumeHere(gen, seam, resume);
    return hasresult ? LLVMGetParam(gen->fn, seam->record ? 2 : 1) : LLVMGetUndef(gen->emptyStructType);
}

// ---- The second halves -------------------------------------------------------

// The entry of a second half: the record's values moved back where they were;
// every drop flag of a variable in scope at the seam that the record does not
// carry says it holds nothing, a lock's guard's that it holds no lock; then
// on to just after the seam
static void genlSeamEntry(GenState *gen, AwaitNode *node, GenSeam *seam) {
    LLVMTypeRef i8 = LLVMInt8TypeInContext(gen->context);
    LLVMValueRef record = seam->record ? LLVMGetParam(gen->fn, 1) : NULL;
    for (uint32_t i = 0; i < seam->nfields; ++i) {
        LLVMValueRef dest = gen->resumedest[i] ? gen->resumedest[i] : genlSeamFieldAt(gen, &seam->fields[i]);
        LLVMBuildStore(gen->builder, LLVMBuildExtractValue(gen->builder, record, i, "saved"), dest);
    }
    for (uint32_t i = 0; i < node->nseamvars; ++i) {
        VarDclNode *var = node->seamvars[i].var;
        if (var->llvmflag == NULL || genlSeamIsSelf(&node->seamvars[i]))
            continue;
        int carried = 0;
        for (uint32_t f = 0; f < seam->nfields; ++f)
            carried |= seam->fields[f].kind == GenSeamFlag && seam->fields[f].var == var;
        if (!carried)
            LLVMBuildStore(gen->builder, LLVMConstInt(i8, DropFlagEmpty, 0), var->llvmflag);
    }
    for (uint32_t i = 0; i < gen->resumeheldcnt; ++i)
        LLVMBuildStore(gen->builder, LLVMConstInt(i8, 0, 0), gen->resumeheld[i]);
    // A future's value waits in a slot, which the arrived path fills too
    if (node->future || node->step)
        LLVMBuildStore(gen->builder, LLVMGetParam(gen->fn, seam->record ? 2 : 1), gen->resumeslot);
    LLVMBuildBr(gen->builder, gen->resumeblk);
}

// One second half: the method generated again, entered just after the seam
static void genlSplitHalf(GenState *gen, FnDclNode *fnnode, AwaitNode *node) {
    GenSeam *seam = node->genseam;
    LLVMValueRef svfn = gen->fn;
    LLVMBuilderRef svbuilder = gen->builder;
    LLVMValueRef svallocaPoint = gen->allocaPoint;
    INode *svfnblock = gen->fnblock;
    FnDclNode *svfndcl = gen->fndcl;
    int svexitzero = gen->exitzero;
    GenRoots svroots;
    genlRootsSave(gen, &svroots);
    uint32_t svtempbase = gen->tempbase;
    gen->tempbase = gen->tempcnt;
    Nodes *svseams = gen->seams;
    AwaitNode *svresumeat = gen->resumeat;
    LLVMValueRef svresumeslot = gen->resumeslot;
    gen->resumeslot = NULL;
    uint32_t svflightbase = gen->flightbase;
    gen->flightbase = gen->flightcnt;

    gen->fn = seam->half;
    gen->fnblock = fnnode->value;
    gen->fndcl = fnnode;
    gen->exitzero = 0;
    gen->seams = awaitSplitOf(fnnode);
    gen->resumeat = node;
    gen->resumeblk = NULL;

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "entry");
    gen->builder = LLVMCreateBuilderInContext(gen->context);
    LLVMPositionBuilderAtEnd(gen->builder, entry);
    LLVMValueRef allocaPoint = LLVMBuildAlloca(gen->builder, LLVMInt32TypeInContext(gen->context), "alloca_point");
    gen->allocaPoint = allocaPoint;

    // The method's parameters: 'self' is the dispatcher's, lent afresh; any
    // other is a local the record fills, or one never used again
    FnSigNode *fnsig = (FnSigNode *)itypeGetTypeDcl(fnnode->vtype);
    uint32_t cnt;
    INode **nodesp;
    int first = 1;
    for (nodesFor(fnsig->parms, cnt, nodesp)) {
        VarDclNode *var = (VarDclNode *)*nodesp;
        var->llvmvar = genlAlloca(gen, genlType(gen, var->vtype), &var->namesym->namestr);
        genlRootNote(gen, var->llvmvar, var->vtype);
        if (first)
            LLVMBuildStore(gen->builder, LLVMGetParam(gen->fn, 0), var->llvmvar);
        genlDropFlagBegin(gen, var, first ? DropFlagWhole : DropFlagEmpty);
        first = 0;
    }

    // The method's body, in a block of its own that no path reaches but a loop
    // leading back to it
    LLVMBasicBlockRef body = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "body");
    LLVMPositionBuilderAtEnd(gen->builder, body);
    genlBlock(gen, (BlockNode *)fnnode->value);
    if (gen->resumeblk == NULL)
        errorUnreachable((INode *)node, "a second half whose seam its method's body never generated");
    else {
        LLVMPositionBuilderAtEnd(gen->builder, entry);
        genlSeamEntry(gen, node, seam);
    }

    genlRootFrame(gen);
    if (LLVMGetInstructionParent(allocaPoint))
        LLVMInstructionEraseFromParent(allocaPoint);
    LLVMDisposeBuilder(gen->builder);

    gen->builder = svbuilder;
    gen->fn = svfn;
    gen->allocaPoint = svallocaPoint;
    gen->fnblock = svfnblock;
    gen->fndcl = svfndcl;
    gen->exitzero = svexitzero;
    gen->tempcnt = gen->tempbase;
    gen->tempbase = svtempbase;
    genlRootsRestore(gen, &svroots);
    gen->seams = svseams;
    gen->resumeat = svresumeat;
    gen->resumeslot = svresumeslot;
    gen->resumeblk = NULL;
    gen->flightcnt = gen->flightbase;
    gen->flightbase = svflightbase;
}

// ---- A message's reply -------------------------------------------------------

// A seam's resume function, '<method>'<n>.resume(state, [id,] data)', which
// the dispatch calls when the reply to its request arrives, with where the
// value returned is in the reply's node: the record taken out of the pending
// table at id, its block freed, and the second half called with the record
// and the value, both moved. Where the method returns a value, the second
// half's is its answer: unless a later seam parked the method again, it goes
// back in the reply the Answer slot holds (answerTo), or is dropped where the
// message was sent with no 'await'
static void genlSeamResume(GenState *gen, FnDclNode *fnnode, AwaitNode *node) {
    GenSeam *seam = node->genseam;
    LLVMValueRef svfn = gen->fn;
    LLVMBuilderRef svbuilder = gen->builder;
    LLVMValueRef svallocaPoint = gen->allocaPoint;
    FnDclNode *svfndcl = gen->fndcl;
    uint32_t svtempbase = gen->tempbase;
    gen->tempbase = gen->tempcnt;
    GenRoots svroots;
    genlRootsSave(gen, &svroots);

    gen->fn = seam->resume;
    gen->fndcl = fnnode;
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "entry");
    gen->builder = LLVMCreateBuilderInContext(gen->context);
    LLVMPositionBuilderAtEnd(gen->builder, entry);
    LLVMValueRef allocaPoint = LLVMBuildAlloca(gen->builder, LLVMInt32TypeInContext(gen->context), "alloca_point");
    gen->allocaPoint = allocaPoint;
    if (gen->opt->debuginfo)
        LLVMSetCurrentDebugLocation2(gen->builder,
            LLVMDIBuilderCreateDebugLocation(gen->context, node->linenbr, 0, LLVMGetSubprogram(gen->fn), NULL));

    ActorInfo *info = genlSplitActor(fnnode);
    LLVMValueRef st = LLVMGetParam(gen->fn, 0);
    LLVMValueRef data = LLVMGetParam(gen->fn, seam->record ? 2 : 1);
    LLVMValueRef args[3];
    unsigned nargs = 0;
    args[nargs++] = st;
    if (seam->record) {
        LLVMValueRef uargs[2] = {genlStateField(gen, info, st, info->pending), LLVMGetParam(gen->fn, 1)};
        LLVMValueRef block = genlCallFn(gen, actorRuntime[ActorRtUnpark], uargs, 2, "block");
        args[nargs++] = LLVMBuildLoad2(gen->builder, seam->record, block, "record");
        genlCallFn(gen, actorRuntime[ActorRtRecordFree], &block, 1, "");
    }
    // A future's waiter holds the future's reference, first, which the value
    // is opened out of
    if (node->step)
        args[nargs++] = data;
    else if (node->future)
        args[nargs++] = genlFutureOpen(gen, node, data);
    else if (genlSeamHasResult(node))
        args[nargs++] = LLVMBuildLoad2(gen->builder, genlType(gen, node->vtype), data, "returned");
    LLVMValueRef ret = LLVMBuildCall2(gen->builder, LLVMGlobalGetValueType(seam->half), seam->half, args, nargs, "");

    if (genlSplitAnswers(fnnode)) {
        INode *rettype = ((FnSigNode *)itypeGetTypeDcl(fnnode->vtype))->rettype;
        LLVMValueRef slot = genlStateField(gen, info, st, info->answer);
        LLVMValueRef to = genlCallFn(gen, actorRuntime[ActorRtAnswerTo], &slot, 1, "answerto");
        LLVMTypeRef usize = genlUsize(gen);
        LLVMValueRef toint = LLVMBuildPtrToInt(gen->builder, to, usize, "");
        LLVMBasicBlockRef answer = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "answer");
        LLVMBasicBlockRef discard = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "discard");
        LLVMBasicBlockRef reply = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "reply");
        LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "done");
        // Parked again by a later seam: no value
        LLVMBuildCondBr(gen->builder, LLVMBuildICmp(gen->builder, LLVMIntEQ, toint, LLVMConstInt(usize, 0, 0), ""), done, answer);
        LLVMPositionBuilderAtEnd(gen->builder, answer);
        LLVMBuildCondBr(gen->builder, LLVMBuildICmp(gen->builder, LLVMIntEQ, toint, LLVMConstInt(usize, 1, 0), ""), discard, reply);
        // Nobody awaits it: it is dropped
        LLVMPositionBuilderAtEnd(gen->builder, discard);
        LLVMValueRef kept = genlAlloca(gen, genlType(gen, rettype), "answer");
        LLVMBuildStore(gen->builder, ret, kept);
        genlFinalizeAt(gen, kept, rettype);
        genlCallFn(gen, actorRuntime[ActorRtAnswered], &slot, 1, "");
        LLVMBuildBr(gen->builder, done);
        // It goes back in the reply, moved
        LLVMPositionBuilderAtEnd(gen->builder, reply);
        LLVMBuildStore(gen->builder, ret, to);
        genlCallFn(gen, actorRuntime[ActorRtAnswered], &slot, 1, "");
        LLVMBuildBr(gen->builder, done);
        LLVMPositionBuilderAtEnd(gen->builder, done);
    }
    LLVMBuildRetVoid(gen->builder);

    genlRootFrame(gen);
    if (LLVMGetInstructionParent(allocaPoint))
        LLVMInstructionEraseFromParent(allocaPoint);
    LLVMDisposeBuilder(gen->builder);
    gen->builder = svbuilder;
    gen->fn = svfn;
    gen->allocaPoint = svallocaPoint;
    gen->fndcl = svfndcl;
    gen->tempcnt = gen->tempbase;
    gen->tempbase = svtempbase;
    genlRootsRestore(gen, &svroots);
}

// The moves that hollowed 'var' where this seam stands (flow found them,
// AwaitNode.hollowed); NULL if it is not hollow there. A move written after
// the seam is not among them. Where flow met the seam with the variable whole
// but the path walk found it hollow, every move that hollowed it on any path.
static Nodes *genlSeamMoves(AwaitNode *node, VarDclNode *var) {
    INode **nodesp;
    uint32_t cnt;
    if (node->hollowed) {
        for (nodesFor(node->hollowed, cnt, nodesp)) {
            if (((HollowNode *)*nodesp)->var == var)
                return ((HollowNode *)*nodesp)->moved;
        }
    }
    return var->hollowall;
}

// A parked record's drop function, '<method>'<n>.drop(record)', which the
// pending table calls when its actor dies with the record parked, its reply
// never to come: the continuation is abandoned. Each value the record holds
// is finalized, in the record's order, which is the order the values would
// have died in; a variable carried with its drop flag only where the flag
// says it holds its whole value. The second half never runs. A sole owner
// whose referent was partly moved out (flow's SeamHollow; on every path, or
// where its flag says hollow) is released as its scope's end releases it, by
// genlHollowReleaseRef: what moved is left to its new holder, the allocation
// is freed.
static void genlSeamDrop(GenState *gen, FnDclNode *fnnode, AwaitNode *node) {
    GenSeam *seam = node->genseam;
    LLVMValueRef svfn = gen->fn;
    LLVMBuilderRef svbuilder = gen->builder;
    LLVMValueRef svallocaPoint = gen->allocaPoint;
    FnDclNode *svfndcl = gen->fndcl;
    uint32_t svtempbase = gen->tempbase;
    gen->tempbase = gen->tempcnt;
    GenRoots svroots;
    genlRootsSave(gen, &svroots);

    gen->fn = seam->drop;
    gen->fndcl = fnnode;
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "entry");
    gen->builder = LLVMCreateBuilderInContext(gen->context);
    LLVMPositionBuilderAtEnd(gen->builder, entry);
    LLVMValueRef allocaPoint = LLVMBuildAlloca(gen->builder, LLVMInt32TypeInContext(gen->context), "alloca_point");
    gen->allocaPoint = allocaPoint;
    if (gen->opt->debuginfo)
        LLVMSetCurrentDebugLocation2(gen->builder,
            LLVMDIBuilderCreateDebugLocation(gen->context, node->linenbr, 0, LLVMGetSubprogram(gen->fn), NULL));

    LLVMTypeRef i8 = LLVMInt8TypeInContext(gen->context);
    LLVMValueRef record = LLVMGetParam(gen->fn, 0);
    for (uint32_t i = 0; i < seam->nfields; ++i) {
        GenSeamField *field = &seam->fields[i];
        if (field->kind == GenSeamFlag || field->type == NULL || !itypeNeedsFinal(field->type))
            continue;
        LLVMValueRef at = LLVMBuildStructGEP2(gen->builder, seam->record, record, i, "dropping");
        LLVMBasicBlockRef endblk = NULL;
        // An owner hollowed at the seam (flow's SeamHollow) is released as its
        // scope's end releases it: what moved out is left, the allocation goes
        SeamVar *sv = field->kind == GenSeamVar ? genlSeamOfVar(node, field->var) : NULL;
        Nodes *moved = sv && (sv->flags & SeamHollow) ? genlSeamMoves(node, field->var) : NULL;
        int hollow = moved != NULL;
        if (field->kind == GenSeamVar && i + 1 < seam->nfields && seam->fields[i + 1].kind == GenSeamFlag
            && seam->fields[i + 1].var == field->var) {
            LLVMValueRef flagat = LLVMBuildStructGEP2(gen->builder, seam->record, record, i + 1, "flag");
            LLVMValueRef held = LLVMBuildLoad2(gen->builder, i8, flagat, "held");
            endblk = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "dropped");
            if (hollow) {
                // A flag that also says which moves hollowed it holds them above its low two bits
                LLVMValueRef state = (field->var->flowtempflags & VarPartFlag)
                    ? LLVMBuildAnd(gen->builder, held, LLVMConstInt(i8, 3, 0), "state") : held;
                LLVMValueRef ishollow = LLVMBuildICmp(gen->builder, LLVMIntEQ, state, LLVMConstInt(i8, DropFlagHollow, 0), "ishollow");
                LLVMBasicBlockRef hollowblk = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "drophollow");
                LLVMBasicBlockRef wholechk = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "dropchk");
                LLVMBuildCondBr(gen->builder, ishollow, hollowblk, wholechk);
                LLVMPositionBuilderAtEnd(gen->builder, hollowblk);
                LLVMValueRef ref = LLVMBuildLoad2(gen->builder, genlType(gen, field->type), at, "hollowref");
                genlHollowReleaseRef(gen, ref, field->var, moved, held);
                LLVMBuildBr(gen->builder, endblk);
                LLVMPositionBuilderAtEnd(gen->builder, wholechk);
            }
            LLVMValueRef whole = LLVMBuildICmp(gen->builder, LLVMIntEQ, held, LLVMConstInt(i8, DropFlagWhole, 0), "whole");
            LLVMBasicBlockRef doblk = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "drop");
            LLVMBuildCondBr(gen->builder, whole, doblk, endblk);
            LLVMPositionBuilderAtEnd(gen->builder, doblk);
        }
        else if (hollow) {
            LLVMValueRef ref = LLVMBuildLoad2(gen->builder, genlType(gen, field->type), at, "hollowref");
            genlHollowReleaseRef(gen, ref, field->var, moved, NULL);
            continue;
        }
        genlFinalizeAt(gen, at, field->type);
        if (endblk) {
            LLVMBuildBr(gen->builder, endblk);
            LLVMPositionBuilderAtEnd(gen->builder, endblk);
        }
    }
    LLVMBuildRetVoid(gen->builder);

    genlRootFrame(gen);
    if (LLVMGetInstructionParent(allocaPoint))
        LLVMInstructionEraseFromParent(allocaPoint);
    LLVMDisposeBuilder(gen->builder);
    gen->builder = svbuilder;
    gen->fn = svfn;
    gen->allocaPoint = svallocaPoint;
    gen->fndcl = svfndcl;
    gen->tempcnt = gen->tempbase;
    gen->tempbase = svtempbase;
    genlRootsRestore(gen, &svroots);
}

// A parked record's trace function, '<method>'<n>.trace(record, mode)', which
// the actor's collector calls on a record in the pending table between
// messages: each traced reference the record holds is handed to its region's
// 'mark', the slot it lies in the record. A variable carried with its drop flag
// is traced only where the flag says it holds its whole value, as it is dropped.
static void genlSeamTrace(GenState *gen, FnDclNode *fnnode, AwaitNode *node) {
    GenSeam *seam = node->genseam;
    LLVMValueRef svfn = gen->fn;
    LLVMBuilderRef svbuilder = gen->builder;
    LLVMValueRef svallocaPoint = gen->allocaPoint;
    FnDclNode *svfndcl = gen->fndcl;
    uint32_t svtempbase = gen->tempbase;
    gen->tempbase = gen->tempcnt;
    GenRoots svroots;
    genlRootsSave(gen, &svroots);

    gen->fn = seam->trace;
    gen->fndcl = fnnode;
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "entry");
    gen->builder = LLVMCreateBuilderInContext(gen->context);
    LLVMPositionBuilderAtEnd(gen->builder, entry);
    LLVMValueRef allocaPoint = LLVMBuildAlloca(gen->builder, LLVMInt32TypeInContext(gen->context), "alloca_point");
    gen->allocaPoint = allocaPoint;
    if (gen->opt->debuginfo)
        LLVMSetCurrentDebugLocation2(gen->builder,
            LLVMDIBuilderCreateDebugLocation(gen->context, node->linenbr, 0, LLVMGetSubprogram(gen->fn), NULL));

    LLVMTypeRef i8 = LLVMInt8TypeInContext(gen->context);
    LLVMValueRef record = LLVMGetParam(gen->fn, 0);
    LLVMValueRef mode = LLVMGetParam(gen->fn, 1);
    for (uint32_t i = 0; i < seam->nfields; ++i) {
        GenSeamField *field = &seam->fields[i];
        if (field->kind == GenSeamFlag || field->type == NULL || !itypeHoldsTraced(field->type))
            continue;
        LLVMValueRef at = LLVMBuildStructGEP2(gen->builder, seam->record, record, i, "tracing");
        LLVMBasicBlockRef endblk = NULL;
        if (field->kind == GenSeamVar && i + 1 < seam->nfields && seam->fields[i + 1].kind == GenSeamFlag
            && seam->fields[i + 1].var == field->var) {
            LLVMValueRef flagat = LLVMBuildStructGEP2(gen->builder, seam->record, record, i + 1, "flag");
            LLVMValueRef held = LLVMBuildLoad2(gen->builder, i8, flagat, "held");
            LLVMValueRef whole = LLVMBuildICmp(gen->builder, LLVMIntEQ, held, LLVMConstInt(i8, DropFlagWhole, 0), "whole");
            LLVMBasicBlockRef doblk = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "trace");
            endblk = LLVMAppendBasicBlockInContext(gen->context, gen->fn, "traced");
            LLVMBuildCondBr(gen->builder, whole, doblk, endblk);
            LLVMPositionBuilderAtEnd(gen->builder, doblk);
        }
        genlTraceAt(gen, at, field->type, mode);
        if (endblk) {
            LLVMBuildBr(gen->builder, endblk);
            LLVMPositionBuilderAtEnd(gen->builder, endblk);
        }
    }
    LLVMBuildRetVoid(gen->builder);

    if (LLVMGetInstructionParent(allocaPoint))
        LLVMInstructionEraseFromParent(allocaPoint);
    LLVMDisposeBuilder(gen->builder);
    gen->builder = svbuilder;
    gen->fn = svfn;
    gen->allocaPoint = svallocaPoint;
    gen->fndcl = svfndcl;
    gen->tempcnt = gen->tempbase;
    gen->tempbase = svtempbase;
    genlRootsRestore(gen, &svroots);
}

void genlSplitHalves(GenState *gen, FnDclNode *fnnode) {
    Nodes *seams = awaitSplitOf(fnnode);
    INode **nodesp;
    uint32_t cnt;
    // A seam the first half did not generate stands where this build generates
    // nothing (an arm a constant of the build rules out, genlIf): no half
    // reaches it, and it has none
    for (nodesFor(seams, cnt, nodesp)) {
        AwaitNode *node = (AwaitNode *)*nodesp;
        if (node->genseam == NULL)
            continue;
        genlSplitHalf(gen, fnnode, node);
        if (node->genseam->resume)
            genlSeamResume(gen, fnnode, node);
        if (node->genseam->drop)
            genlSeamDrop(gen, fnnode, node);
        if (node->genseam->trace)
            genlSeamTrace(gen, fnnode, node);
    }
}
