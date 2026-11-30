/** Handling for 'await' nodes
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"

#include <stdio.h>
#include <string.h>

int awaitDirect = 0;

// Create a new await node
AwaitNode *newAwaitNode() {
    AwaitNode *node;
    newNode(node, AwaitNode, AwaitTag);
    node->vtype = unknownType;
    node->exp = NULL;
    node->hollowed = NULL;
    node->seamvars = NULL;
    node->nseamvars = 0;
    node->seamcap = 0;
    node->seamno = 0;
    node->genseam = NULL;
    node->message = NULL;
    node->awaitable = NULL;
    node->future = NULL;
    node->par = 0;
    node->step = 0;
    node->walked = 0;
    node->genpar = NULL;
    return node;
}

SelfActorNode *newSelfActorNode() {
    SelfActorNode *node;
    newNode(node, SelfActorNode, SelfActorTag);
    node->vtype = unknownType;
    return node;
}

static AwaitReplyNode *newAwaitReplyNode(AwaitNode *await, INode *type) {
    AwaitReplyNode *node;
    newNode(node, AwaitReplyNode, AwaitReplyTag);
    inodeLexCopy((INode *)node, (INode *)await);
    node->vtype = type;
    node->await = await;
    return node;
}

// Clone await: what a walk found at the seam is the original's own
INode *cloneAwaitNode(CloneState *cstate, AwaitNode *node) {
    AwaitNode *newnode;
    newnode = memAllocBlk(sizeof(AwaitNode));
    memcpy(newnode, node, sizeof(AwaitNode));
    newnode->exp = cloneNode(cstate, node->exp);
    newnode->hollowed = NULL;
    newnode->seamvars = NULL;
    newnode->nseamvars = 0;
    newnode->seamcap = 0;
    newnode->seamno = 0;
    newnode->genseam = NULL;
    newnode->message = NULL;
    newnode->awaitable = NULL;
    newnode->future = NULL;
    newnode->walked = 0;
    newnode->step = 0;
    newnode->genpar = NULL;
    return (INode *)newnode;
}

// Serialize await
void awaitPrint(AwaitNode *node) {
    inodeFprint("(await, ");
    inodePrintNode(node->exp);
    inodeFprint(")");
}

// Name resolution of await
void awaitNameRes(NameResState *pstate, AwaitNode *node) {
    inodeNameRes(pstate, &node->exp);
}

// Where may 'selfactor' stand, and a behaviour be sent through 'self'? In a
// method of an actor's state, where the state is in the actor: its 'init'
// too, which runs on the state in the actor's block, the actor real already
// (parseactor.c), so what it sends waits in the mailbox until the init has
// returned; but not its 'final', which runs as it dies (conc-sharing.html: an
// actor's body is fields, an init, behaviours, synchronous methods, a final).
static char *actorMethodNotPlaced(FnDclNode *fn) {
    if (fn == NULL)
        return "outside any function";
    if (!(fn->flags & FlagMethFld) || !actorIsState(inodeGetOwner((INode *)fn)))
        return "in a function that is not a method of an actor";
    if (fn->namesym == finalName)
        return "in an actor's finalizer, which runs as the actor dies";
    return NULL;
}

// Where may 'await' stand? In a behaviour, a method declared 'async fn': a
// seam is a return to the actor's dispatcher, which runs a behaviour as a
// message. Every 'fn' of an actor -- its 'init', its 'final', a helper -- is
// synchronous, run inside whatever called it, which a seam cannot cut. NULL
// where it may, and otherwise why not, written into 'buf'
static char *awaitNotPlaced(FnDclNode *fn, char *buf, size_t size) {
    if (fn == NULL)
        return "This one is outside any function.";
    if (actorOfBehaviour(fn))
        return NULL;
    GenInfo *gen = yieldAny() ? yieldGenOf(fn) : NULL;
    if (gen && gen->isasync)
        return NULL;
    if (gen)
        return "This one is in a generator not declared 'async': only 'async fn ... yields' may 'await' in its body.";
    ActorInfo *info = (fn->flags & FlagMethFld) ? actorOfState(inodeGetOwner((INode *)fn)) : NULL;
    if (info == NULL)
        return "This one is in a function that is not an actor's behaviour.";
    Name *actorname = info->handle->namesym;
    if (fn->namesym == initName || fn->overloadsym == initName)
        snprintf(buf, size, "This one is in actor %s's initializer, which runs on the thread making the actor, before any dispatcher has it.",
            &actorname->namestr);
    else if (fn->namesym == finalName)
        snprintf(buf, size, "This one is in actor %s's finalizer, which runs as the actor dies.", &actorname->namestr);
    else
        snprintf(buf, size, "This one is in %s, a 'fn' of actor %s's: synchronous, run inside the method that calls it, which cannot pause partway through a call. An 'await' belongs at the top of a behaviour: await there, and push the synchronous work down, onto a helper like this one or a type the actor owns, to run between the awaits.",
            &fn->namesym->namestr, &actorname->namestr);
    return buf;
}

// A seam that waits for a reply calls the actors package's functions and the
// ones the awaiting actor's declaration generated for its seams: each is
// demanded, so that it is checked and generated. False, reported, where the
// package lacks one
static int awaitDemandRuntime(TypeCheckState *pstate, AwaitNode *node) {
    // An async generator's await makes its envelope as the walker's wake says
    GenInfo *gen = yieldAny() ? yieldGenOf(pstate->fn) : NULL;
    ActorInfo *awaiter = gen ? NULL : actorOfState(inodeGetOwner((INode *)pstate->fn));
    if (!gen && (awaiter == NULL || awaiter->replyfn == NULL || awaiter->replyidfn == NULL)) {
        errorUnreachable((INode *)node, "an 'await' in an actor generated no functions for its seams");
        return 0;
    }
    for (int i = 0; i < ActorRtCount; ++i) {
        if (actorRuntime[i] == NULL) {
            errorMsgNode((INode *)node, ErrorActorRuntime,
                "'await' needs the actors package's %s, which the package this module imports as actors does not have.",
                actorRuntimeNames[i]);
            return 0;
        }
        fnCallDemandCandidates((INode *)actorRuntime[i]);
    }
    if (awaiter) {
        fnCallDemandCandidates((INode *)awaiter->replyfn);
        fnCallDemandCandidates((INode *)awaiter->replyidfn);
    }
    return 1;
}

// What is awaited is an operation: a value of an instance of the actors
// package's Awaitable[R], which an I/O operation of the aio package's is. Its
// maker starts it at the seam, handed the envelope of the reply its answer, an
// R, comes back in, as a behaviour's value does; the 'await''s value is that
// R. What R is, and so what the second half sees, is the operation's to
// declare: an I/O operation's is a Result, success or the system's failure,
// as a synchronous call that can fail answers. Nothing is added by 'await'
// itself. That result should be used: an 'await' on an operation whose value
// is unwanted -- a statement of its own -- is warned by the block that drops
// it (WarnDiscard, discardCheck), and compiles, the answer dropped
static void awaitOperation(TypeCheckState *pstate, AwaitNode *node) {
    INode *result = actorAwaitableResult(((IExpNode *)node->exp)->vtype);
    if (result == NULL)
        return;
    if (node->awaitable == NULL && !awaitDemandRuntime(pstate, node)) {
        node->vtype = errorType;
        return;
    }
    node->awaitable = itypeGetTypeDcl(((IExpNode *)node->exp)->vtype);
    node->vtype = result;
}

// What is awaited is a behaviour of an actor -- a call of a handle's method
// that sends one -- when the behaviour returns a value: it is sent awaited.
// The call is made the handle's second method for it, which takes the
// reply's envelope as well, and the envelope is the call's last argument;
// the 'await''s value is what the behaviour returns. Its signature, as the
// author wrote it, is unchanged: the envelope is in the message, not in any
// parameter list. A behaviour that returns nothing sends no reply: whether
// one is sent is the behaviour's signature to say, never the caller's
static void awaitMessage(TypeCheckState *pstate, AwaitNode *node) {
    // Checked again: the call is the awaited one already
    if (node->message) {
        node->vtype = actorMessageReturns(node->message);
        return;
    }
    if (node->exp->tag != FnCallTag)
        return;
    FnCallNode *call = (FnCallNode *)node->exp;
    if (call->objfn == NULL || !isNameUseNode(call->objfn))
        return;
    INode *dcl = ((NameUseNode *)call->objfn)->dclnode;
    if (dcl == NULL || dcl->tag != FnDclTag)
        return;
    ActorInfo *callee;
    ActorMessage *msg = actorMessageOfSend((FnDclNode *)dcl, &callee);
    if (msg == NULL)
        return;
    if (msg->ask == NULL) {
        errorMsgNode((INode *)node, ErrorAwaitVoid,
            "'await' waits for a behaviour's reply, and %s returns nothing, so it sends none: a behaviour with no return type owes its caller nothing. If the caller needs to know %s finished, declare a return type -- a status saying whether it worked -- and await that.",
            &msg->method->namesym->namestr, &msg->method->namesym->namestr);
        node->vtype = errorType;
        return;
    }
    if (!awaitDemandRuntime(pstate, node))
        return;
    fnCallDemandCandidates((INode *)msg->ask);
    // The requirement of an instance of a generic trait's handle is the template's,
    // in its type parameters: its future-giving method stands for it
    FnDclNode *behaviour = msg->generic ? msg->future : msg->method;
    fnCallDemandCandidates((INode *)behaviour);

    FnSigNode *asksig = (FnSigNode *)msg->ask->vtype;
    NameUseNode *askuse = (NameUseNode *)call->objfn;
    askuse->dclnode = (INode *)msg->ask;
    askuse->vtype = (INode *)asksig;
    INode *envtype = ((VarDclNode *)nodesGet(asksig->parms, asksig->parms->used - 1))->vtype;
    nodesAdd(&call->args, (INode *)newAwaitReplyNode(node, envtype));
    node->message = behaviour;
    node->vtype = actorMessageReturns(behaviour);
}

// What is awaited is a future, a value of an instance of the actors package's
// Future[T]: what a call of a behaviour returning a T gives where its value is
// used, stored and perhaps handed on. The seam parks on it unless it has its
// ending already, and the 'await''s value is the T opened out of it, a panic
// if it never arrived. Its value may go unused, as a behaviour's reply's may
static void awaitFuture(TypeCheckState *pstate, AwaitNode *node) {
    INode *result = actorFutureResult(((IExpNode *)node->exp)->vtype);
    if (result == NULL)
        return;
    if (node->future == NULL && !awaitDemandRuntime(pstate, node)) {
        node->vtype = errorType;
        return;
    }
    node->future = itypeGetTypeDcl(((IExpNode *)node->exp)->vtype);
    node->vtype = result;
}

// What is awaited is none of the three above, but its type has a method named
// 'await' (the convention: C#'s GetAwaiter). It takes only 'self' and gives the
// operation or the future the wait is on, an Awaitable[R] or a Future[T], so
// 'await x' is 'await x.await()' and the call's type gives the seam its case.
// A library type builds its answer with Awaitable.make or Awaitable.of, which
// hand it the envelope and carry the exactly-once contract; nothing in the
// reply protocol knows of the type. A type without the method is left as it
// was (refused by the seam's report, ErrorAwaitNotFuture); one whose method
// takes more than 'self' or gives neither type is ErrorAwaitMethod
static void awaitMethod(TypeCheckState *pstate, AwaitNode *node) {
    static Name *awaitName = NULL;
    if (awaitName == NULL)
        awaitName = nametblFind("await", 5);
    INode *type = iexpGetDerefTypeDcl(node->exp);
    if (type == NULL || !isMethodType(type))
        return;
    INode *found = iNsTypeFindFnField((INsTypeNode *)type, awaitName);
    if (found != NULL && found->tag == FnOverloadDclTag) {
        errorMsgNode((INode *)node, ErrorAwaitMethod,
            "The 'await' method of %s is overloaded, and the convention needs exactly one: it takes only 'self', 'await x' being 'await x.await()'. Keep the one that takes only 'self' and rename the others.",
            itypeName(((IExpNode *)node->exp)->vtype));
        node->vtype = errorType;
        return;
    }
    if (found == NULL || found->tag != FnDclTag)
        return;
    FnDclNode *dcl = (FnDclNode *)found;
    if (dcl->vtype == NULL || dcl->vtype->tag != FnSigTag)
        return;
    if (((FnSigNode *)dcl->vtype)->parms->used != 1) {
        errorMsgNode((INode *)node, ErrorAwaitMethod,
            "The 'await' method of %s makes it awaitable, and takes only 'self': it is called for the wait, 'await x' being 'await x.await()', and gives the Awaitable[R] or Future[T] to wait on.",
            itypeName(((IExpNode *)node->exp)->vtype));
        node->vtype = errorType;
        return;
    }
    FnCallNode *call = newFnCallLower(node->exp, node->exp, 1);
    call->methfld = (INode *)newMemberUseNode(awaitName);
    inodeLexCopy(call->methfld, node->exp);
    // The operand was checked above, once: the call's own check must not walk it
    // again, which would repeat its diagnostics and, for an operand holding an
    // 'await' of its own, check that one twice at every level of nesting
    call->flags |= FlagRcvChecked;
    node->exp = (INode *)call;
    if (!iexpTypeCheckAny(pstate, &node->exp)) {
        node->vtype = errorType;
        return;
    }
    awaitOperation(pstate, node);
    if (node->awaitable == NULL)
        awaitFuture(pstate, node);
    if (node->awaitable == NULL && node->future == NULL) {
        errorMsgNode((INode *)node, ErrorAwaitMethod,
            "The 'await' method of %s gives %s, and the wait is on an Awaitable[R], an operation its maker starts at the seam, or a Future[T]: build one with Awaitable.make or Awaitable.of, or return the future to wait on.",
            itypeName(type), itypeName(((IExpNode *)node->exp)->vtype));
        node->vtype = errorType;
    }
}

// The seam at the end of a 'parallel each' written in a behaviour: what it
// waits for is the loop's last piece, which makes the actor runnable with the
// rest of the behaviour ahead of its mailbox (the actors package's parSeam).
// It is a statement that follows the loop, and waits for nothing the checker
// sees: its operand is nil. NULL, reported, where the package lacks a function
// the seam calls
AwaitNode *awaitParNew(TypeCheckState *pstate, INode *lexnode) {
    AwaitNode *node = newAwaitNode();
    inodeLexCopy((INode *)node, lexnode);
    node->par = 1;
    node->exp = (INode *)newNilLitNode();
    inodeLexCopy(node->exp, lexnode);
    if (!awaitDemandRuntime(pstate, node))
        return NULL;
    return node;
}

// The type of the hidden last parameter of the function a call is of, where it
// is an async generator's step: a pointer to the actors package's StepWake
static INode *awaitStepParm(FnCallNode *call) {
    if (actorStepWake == NULL || call->objfn == NULL || !isExpNode(call->objfn) || ((IExpNode *)call->objfn)->vtype == NULL)
        return NULL;
    INode *type = itypeGetTypeDcl(((IExpNode *)call->objfn)->vtype);
    if (type->tag == RefTag || type->tag == PtrTag || type->tag == VirtRefTag)
        type = itypeGetTypeDcl(((RefNode *)type)->vtexp);
    if (type->tag != FnSigTag)
        return NULL;
    Nodes *parms = ((FnSigNode *)type)->parms;
    if (parms->used < 2)
        return NULL;
    INode *last = ((VarDclNode *)nodesGet(parms, parms->used - 1))->vtype;
    INode *ptr = last ? itypeGetTypeDcl(last) : NULL;
    if (ptr == NULL || ptr->tag != PtrTag || itypeGetTypeDcl(((StarNode *)ptr)->vtexp) != (INode *)actorStepWake)
        return NULL;
    return last;
}

int awaitIsStepCall(FnCallNode *call) {
    return call->args && call->args->used >= 2 && awaitStepParm(call) != NULL;
}

// 'await g.next()', or with a two-way generator's input: the call's last
// argument, its parameter's default so far, is the wake the seam hands the step
static int awaitStep(TypeCheckState *pstate, AwaitNode *node) {
    if (node->step) {
        node->vtype = ((IExpNode *)node->exp)->vtype;
        return 1;
    }
    if (node->exp->tag != FnCallTag || !awaitIsStepCall((FnCallNode *)node->exp))
        return 0;
    FnCallNode *call = (FnCallNode *)node->exp;
    if (!awaitDemandRuntime(pstate, node)) {
        node->vtype = errorType;
        return 1;
    }
    INode **wakep = &nodesGet(call->args, call->args->used - 1);
    *wakep = (INode *)newAwaitReplyNode(node, awaitStepParm(call));
    node->step = 1;
    node->vtype = call->vtype;
    return 1;
}

// Type check await
void awaitTypeCheck(TypeCheckState *pstate, AwaitNode *node, INode *expectType) {
    char buf[600];
    // The end of a 'parallel each': nothing is awaited, and its value is void
    if (node->par) {
        if (iexpTypeCheckAny(pstate, &node->exp))
            node->vtype = ((IExpNode *)node->exp)->vtype;
        return;
    }
    // A GPU has no actors to wait on and no threads to run meanwhile
    if (flowGpu) {
        errorMsgNode((INode *)node, ErrorGpuUnavailable,
            "In GPU code there is no 'await': it parks an actor's behaviour while other threads run, and a GPU has no actors and no threads.");
        node->vtype = errorType;
        return;
    }
    char *where = awaitNotPlaced(pstate->fn, buf, sizeof(buf));
    if (where)
        errorMsgNode((INode *)node, ErrorAwaitPlace,
            "'await' stands only in an actor's behaviour, declared 'async fn', where the behaviour is cut and returns to the actor's dispatcher to wait. %s",
            where);
    // A behaviour's call awaited is sent awaited, never for a future
    INode *svoperand = actorAwaitOperand;
    actorAwaitOperand = node->exp;
    int typed = iexpTypeCheckAny(pstate, &node->exp);
    actorAwaitOperand = svoperand;
    if (!typed)
        return;
    // Refused, it has no value, which is not reported again where it is used
    if (where) {
        node->vtype = errorType;
        return;
    }
    node->vtype = ((IExpNode *)node->exp)->vtype;
    if (awaitStep(pstate, node))
        return;
    awaitMessage(pstate, node);
    if (node->message == NULL)
        awaitOperation(pstate, node);
    if (node->message == NULL && node->awaitable == NULL)
        awaitFuture(pstate, node);
    if (node->message == NULL && node->awaitable == NULL && node->future == NULL)
        awaitMethod(pstate, node);
}

// 'selfactor' is the actor's own handle: another owner of its mailbox, made
// from the state by the function the actor's declaration generated for it.
// It stands in any method of the actor's, its 'init' included, but its
// 'final', which runs as it dies, when nothing may own it again
void selfActorTypeCheck(TypeCheckState *pstate, INode **nodep) {
    INode *node = *nodep;
    char *where = actorMethodNotPlaced(pstate->fn);
    if (where) {
        errorMsgNode(node, ErrorSelfActorPlace,
            "'selfactor', the actor's own handle, stands only in an actor's method; this one is %s.", where);
        ((IExpNode *)node)->vtype = errorType;
        return;
    }
    ActorInfo *info = actorOfState(inodeGetOwner((INode *)pstate->fn));
    if (info == NULL || info->selffn == NULL) {
        errorUnreachable(node, "a 'selfactor' whose actor generated no function for it");
        ((IExpNode *)node)->vtype = errorType;
        return;
    }
    VarDclNode *self = (VarDclNode *)nodesGet(((FnSigNode *)pstate->fn->vtype)->parms, 0);
    NameUseNode *selfuse = newNameUseNode(selfName);
    inodeLexCopy((INode *)selfuse, node);
    selfuse->dclnode = (INode *)self;
    NameUseNode *fnuse = newNameUseNode(info->selffn->namesym);
    inodeLexCopy((INode *)fnuse, node);
    fnuse->dclnode = (INode *)info->selffn;
    FnCallNode *call = newFnCallLower(node, (INode *)fnuse, 1);
    nodesAdd(&call->args, (INode *)selfuse);
    *nodep = (INode *)call;
    inodeTypeCheckAny(pstate, nodep);
}

// A behaviour runs only as its dispatcher calls it, for a message: so
// 'self.m()', m one of the actor's behaviours, written in any of its other
// methods, is a send to the actor itself, as 'selfactor.m()' is. The caller
// goes on at once, with no seam; m runs later, when the actor takes the
// message up. The receiver becomes the actor's handle, made from the state
// by the function 'selfactor' is (Counter.self'), and the call then selects
// the handle's method sending m. Only the method's own 'self' is known to be
// the state of an actor the runtime holds: a behaviour reached through any
// other borrow of a state, a parameter's, is refused, as it is in
// the actor's 'final', where 'selfactor' is. In its 'init' it is a send, as
// anywhere: the init runs on the state in the actor (parseactor.c), and the
// message waits until the init has returned.
int selfActorSend(TypeCheckState *pstate, FnCallNode *call, INode *objdereftype) {
    ActorInfo *info = actorOfState(objdereftype);
    if (info == NULL || pstate->fn == info->dispatch
        || call->methfld == NULL || !isNameUseNode(call->methfld))
        return 0;
    Name *methsym = ((NameUseNode *)call->methfld)->namesym;
    if (actorMessageNamed(info, methsym) == NULL)
        return 0;
    Name *actorname = info->handle->namesym;
    char *where = actorMethodNotPlaced(pstate->fn);
    if (where == NULL && actorOfState(inodeGetOwner((INode *)pstate->fn)) != info)
        where = "in a method of another actor";
    if (where) {
        errorMsgNode((INode *)call, ErrorBehaviourSend,
            "%s is a behaviour of actor %s's, so calling it sends it to the actor, as a message; this call is %s, where there is no actor to send it to.",
            &methsym->namestr, &actorname->namestr, where);
        call->vtype = errorType;
        return -1;
    }
    VarDclNode *self = (VarDclNode *)nodesGet(((FnSigNode *)pstate->fn->vtype)->parms, 0);
    INode *obj = call->objfn;
    if (!isNameUseNode(obj) || ((NameUseNode *)obj)->dclnode != (INode *)self) {
        errorMsgNode((INode *)call, ErrorBehaviourSend,
            "%s is a behaviour of actor %s's, so calling it sends it to the actor whose state it is reached through, and only this method's own 'self' is the state of an actor the runtime holds. Send it through 'self', 'selfactor' or another of the actor's handles.",
            &methsym->namestr, &actorname->namestr);
        call->vtype = errorType;
        return -1;
    }
    if (info->selffn == NULL) {
        errorUnreachable((INode *)call, "a behaviour whose actor generated no function for its handle");
        call->vtype = errorType;
        return -1;
    }
    NameUseNode *selfuse = newNameUseNode(selfName);
    inodeLexCopy((INode *)selfuse, obj);
    selfuse->dclnode = (INode *)self;
    NameUseNode *fnuse = newNameUseNode(info->selffn->namesym);
    inodeLexCopy((INode *)fnuse, obj);
    fnuse->dclnode = (INode *)info->selffn;
    FnCallNode *handle = newFnCallLower(obj, (INode *)fnuse, 1);
    nodesAdd(&handle->args, (INode *)selfuse);
    call->objfn = (INode *)handle;
    inodeTypeCheckAny(pstate, &call->objfn);
    return 1;
}

// *********************
// The unbuilt seam's report
// *********************

typedef struct {
    char *buf;
    size_t size;
    size_t len;
    int count;
} SeamList;

static void seamListPut(SeamList *list, char *text) {
    if (list->len >= list->size)
        return;
    int n = snprintf(list->buf + list->len, list->size - list->len, "%s%s", list->count ? ", " : "", text);
    if (n > 0)
        list->len += (size_t)n < list->size - list->len ? (size_t)n : list->size - list->len - 1;
    ++list->count;
}

// A variable as the reader would name it: by its name, or a temporary, which
// no source names, by where it was made
static void seamListVar(SeamList *list, SeamVar *sv, int guard) {
    VarDclNode *var = sv->var;
    char name[160];
    if (guard)
        snprintf(name, sizeof(name), "the lock taken at %u:%u", var->linenbr, (uint32_t)(var->srcp - var->linep) + 1);
    else if (var->namesym == tempLocalName || var->namesym == tempName)
        snprintf(name, sizeof(name), "the temporary made at %u:%u", var->linenbr, (uint32_t)(var->srcp - var->linep) + 1);
    else
        snprintf(name, sizeof(name), "%s", &var->namesym->namestr);
    seamListPut(list, name);
}

// Is this the actor's own 'self', which the dispatcher lends the second half
// afresh rather than the record carrying it?
static int seamIsSelf(SeamVar *sv) {
    return (sv->flags & SeamParm) && sv->var->namesym == selfName;
}

// Each 'await' reported, with what its seam would have done, which pins the
// seam's rules where nothing is generated. Where 'notfuture', each is in a
// behaviour and waits for no answer -- what it awaits is no behaviour's
// reply, no future and no operation -- and is refused as such; otherwise it
// stands where the split is not built
static void awaitReportSeams(Nodes *awaits, int notfuture) {
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(awaits, cnt, nodesp)) {
        AwaitNode *node = (AwaitNode *)*nodesp;
        char lead[600];
        int code = ErrorUnbuiltAwait;
        snprintf(lead, sizeof(lead), "'await' is not built yet, so nothing is generated for it.");
        if (notfuture) {
            char tname[256] = "";
            INode *type = ((IExpNode *)node->exp)->vtype;
            if (type && itypeGetTypeDcl(type)->tag == VoidTag)
                snprintf(tname, sizeof(tname), "call that gives nothing");
            else if (type)
                itypeSpellCat(tname, sizeof(tname), type, 0);
            code = ErrorAwaitNotFuture;
            snprintf(lead, sizeof(lead),
                "'await' waits for an answer: a behaviour's reply, a future a behaviour's call gave, an operation, or a value whose type has an 'await' method taking only 'self' that gives one. This one awaits a %s, which is none of them, so nothing is generated for it.",
                tname);
        }
        char *unbuilt = lead;
        if (!node->walked) {
            errorMsgNode((INode *)node, code, "%s No path reaches this seam.", unbuilt);
            continue;
        }
        char record[512], finals[512], ended[512], locks[512], behind[512];
        SeamList lrecord = {record, sizeof(record), 0, 0};
        SeamList lfinals = {finals, sizeof(finals), 0, 0};
        SeamList lended = {ended, sizeof(ended), 0, 0};
        SeamList llocks = {locks, sizeof(locks), 0, 0};
        SeamList lbehind = {behind, sizeof(behind), 0, 0};
        record[0] = finals[0] = ended[0] = locks[0] = behind[0] = '\0';
        for (uint32_t i = 0; i < node->nseamvars; ++i) {
            SeamVar *sv = &node->seamvars[i];
            if (seamIsSelf(sv))
                continue;
            if (sv->flags & SeamEnds)
                seamListVar(&lended, sv, 0);
            if (!(sv->flags & SeamOpen))
                continue;
            // The seam's order: every borrow ends, a lock's guard with its
            // borrow; then what is used after it, and every droppable still
            // holding its value, moves into the record; the rest is left
            if (sv->flags & SeamGuard)
                seamListVar(&llocks, sv, 1);
            else if (sv->flags & (SeamLive | SeamDies))
                seamListVar(&lrecord, sv, 0);
            else
                seamListVar(&lbehind, sv, 0);
        }
        // What the record holds dies where the single-scope reading says, so in
        // the order it would have: the statement's temporaries, then the locals
        // and the parameters, the last declared first
        for (uint32_t i = node->nseamvars; i > 0; --i) {
            SeamVar *sv = &node->seamvars[i - 1];
            if (!seamIsSelf(sv) && (sv->flags & SeamOpen) && (sv->flags & SeamDies) && !(sv->flags & SeamGuard))
                seamListVar(&lfinals, sv, 0);
        }
        errorMsgNode((INode *)node, code,
            "%s Its seam would end the borrows held by [%s]; give back [%s]; move into the continuation's record [%s], finalized as if the method were not cut, in the order [%s]; and leave behind [%s].",
            unbuilt, ended, locks, record, finals, behind);
    }
}

void awaitReportUnbuilt(Nodes *awaits) {
    awaitReportSeams(awaits, 0);
}

// *********************
// The split: a message's seams, generated as the method's first half and a
// second half for each seam (genllvm/genlawait.c)
// *********************

int awaitIsGuardType(INode *type) {
    INode *typedcl = type ? itypeGetTypeDcl(type) : NULL;
    return typedcl && typedcl->tag == RefTag && permHeldKind(((RefNode *)typedcl)->perm);
}

// The split functions and their seams
static FnDclNode **splitfns = NULL;
static Nodes **splitawaits = NULL;
static uint32_t splitcnt = 0;
static uint32_t splitmax = 0;

Nodes *awaitSplitOf(FnDclNode *fn) {
    for (uint32_t i = 0; i < splitcnt; ++i) {
        if (splitfns[i] == fn)
            return splitawaits[i];
    }
    return NULL;
}

static void awaitSplitAdd(FnDclNode *fn, Nodes *awaits) {
    if (splitcnt == splitmax) {
        uint32_t newmax = splitmax ? splitmax * 2 : 16;
        FnDclNode **fns = (FnDclNode **)memAllocBlk(newmax * sizeof(FnDclNode *));
        Nodes **lists = (Nodes **)memAllocBlk(newmax * sizeof(Nodes *));
        if (splitcnt) {
            memcpy(fns, splitfns, splitcnt * sizeof(FnDclNode *));
            memcpy(lists, splitawaits, splitcnt * sizeof(Nodes *));
        }
        splitfns = fns;
        splitawaits = lists;
        splitmax = newmax;
    }
    splitfns[splitcnt] = fn;
    splitawaits[splitcnt++] = awaits;
}

// A behaviour: a method of an actor's state declared 'async fn', which its
// dispatcher runs for a message sent to it. An 'await' anywhere else was
// refused where it stands (awaitTypeCheck), so only a behaviour is split
static int awaitIsMessage(FnDclNode *fn) {
    return actorOfBehaviour(fn) != NULL;
}

static int awaitWalk(INode *node, int check, uint32_t *bad);

void awaitLeftCallMsg(INode *left, char *what) {
    errorMsgNode(left, ErrorAwaitLeftCall,
        "%s, written to the left of an 'await' in the same statement, is made by a call or a temporary, and is used after the 'await'. The rest of the statement runs after the 'await', which ends every borrow: only a plain path -- a local, 'self', a field, an element at a plain index -- is reached again there, never what a call made. Bind what the call makes to a local first, and use the local here.",
        what);
}

// A place, or a place's base, written to the left of a seam in its statement
// and reached after it, that is no plain path
static void awaitLeftCall(INode *left, char *what, uint32_t *bad) {
    awaitLeftCallMsg(left, what);
    ++*bad;
}

// Each 'await' in 'node' -- in what it awaits too -- reported once as standing
// where the split is not built, for the reason 'why' its construct gives
static void awaitReportIn(INode *node, char *why, uint32_t *bad);

static void awaitReportNodes(Nodes *nodes, char *why, uint32_t *bad) {
    INode **nodesp;
    uint32_t cnt;
    if (nodes == NULL)
        return;
    for (nodesFor(nodes, cnt, nodesp))
        awaitReportIn(*nodesp, why, bad);
}

// The children of a node, each handed to 'awaitWalk'; answers whether any holds an 'await'
static int awaitWalkNodes(Nodes *nodes, int check, uint32_t *bad) {
    if (nodes == NULL)
        return 0;
    int found = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(nodes, cnt, nodesp))
        found |= awaitWalk(*nodesp, check, bad);
    return found;
}

// A part of a construct where a seam cannot be split yet: what generating the
// construct holds across the part is an address, or memory being filled, not
// a value a record can carry. Each 'await' in the part is reported
static int awaitWalkUnsplit(INode *part, int check, uint32_t *bad, char *why) {
    if (!awaitWalk(part, 0, bad))
        return 0;
    if (check)
        awaitReportIn(part, why, bad);
    return 1;
}

// Walk 'node', answering whether an 'await' stands in it. Where 'check', each
// 'await' standing where the split is not built is reported, and counted in '*bad'
static int awaitWalk(INode *node, int check, uint32_t *bad) {
    if (node == NULL)
        return 0;
    switch (node->tag) {
    case AwaitTag:
        awaitWalk(((AwaitNode *)node)->exp, check, bad);
        return 1;
    // A function declared inside is lifted out: its seams are its own
    case FnDclTag:
        return 0;
    case VarDclTag:
        return awaitWalk(((VarDclNode *)node)->value, check, bad);
    case BlockTag:
        return awaitWalkNodes(((BlockNode *)node)->stmts, check, bad);
    case IfTag:
        return awaitWalkNodes(((IfNode *)node)->condblk, check, bad);
    case BreakTag:
    case ContinueTag:
    case BlockRetTag:
    case ReturnTag:
        return awaitWalk(((BreakRetNode *)node)->exp, check, bad);
    // The value is made first, then the place's address is taken, after any
    // seam in the place, the value in flight across it. Only a simple
    // assignment's places are split, a parallel assignment's among them
    case AssignTag:
    {
        AssignNode *assign = (AssignNode *)node;
        int found = awaitWalk(assign->rval, check, bad);
        if (assign->assignType == NormalAssign && assign->lval->tag != VTupleTag)
            found |= awaitWalk(assign->lval, check, bad);
        // A parallel assignment's places are reached after the value, each of
        // them as an assignment's is
        else if (assign->assignType == NormalAssign) {
            INode **elemp;
            uint32_t ecnt;
            for (nodesFor(((TupleNode *)assign->lval)->elems, ecnt, elemp)) {
                int rootseam;
                // A place whose seam is not in an index is no early one
                if (awaitWithin(*elemp) && (awaitChainLevels(*elemp, &rootseam) == NULL || rootseam))
                    found |= awaitWalkUnsplit(*elemp, check, bad, "in the places a parallel assignment stores into");
                else
                    found |= awaitWalk(*elemp, check, bad);
            }
        }
        else
            found |= awaitWalkUnsplit(assign->lval, check, bad,
                "in the place an assignment stores into whose old value is its value");
        return found;
    }
    // The side holding a seam reaches its place first; the other, after the
    // seam, must be reached again there. Where both hold one, the indexes of
    // both are made first, the left side's before the right's
    case SwapTag:
    {
        SwapNode *swap = (SwapNode *)node;
        int inl = awaitWalk(swap->lval, 0, bad);
        int inr = awaitWalk(swap->rval, 0, bad);
        if (inl && inr) {
            if (check) {
                int rootl, rootr;
                Nodes *levelsl = awaitChainLevels(swap->lval, &rootl);
                Nodes *levelsr = awaitChainLevels(swap->rval, &rootr);
                if (levelsl == NULL || levelsr == NULL || rootl || rootr) {
                    awaitReportIn(swap->lval, "in both places a swap exchanges", bad);
                    awaitReportIn(swap->rval, "in both places a swap exchanges", bad);
                }
                else {
                    awaitWalk(swap->lval, check, bad);
                    awaitWalk(swap->rval, check, bad);
                }
            }
            return 1;
        }
        if (!inl && !inr)
            return 0;
        if (check) {
            awaitWalk(inl ? swap->lval : swap->rval, check, bad);
            awaitWalk(inl ? swap->rval : swap->lval, check, bad);
            if (inr && !awaitIsPath(swap->lval))
                awaitLeftCall(swap->lval, "This place", bad);
        }
        return 1;
    }
    case VTupleTag:
        return awaitWalkNodes(((TupleNode *)node)->elems, check, bad);
    // An array's contents that repeat a value, fill a size, or are written with
    // several sizes are filled in memory an element at a time
    case ArrayLitTag:
    {
        ArrayNode *lit = (ArrayNode *)node;
        if (lit->repeats || lit->nsizes > 1 || (lit->dimens && lit->dimens->used > 0)) {
            int found = 0;
            INode **nodesp;
            uint32_t cnt;
            for (nodesFor(lit->elems, cnt, nodesp))
                found |= awaitWalkUnsplit(*nodesp, check, bad,
                    "in an array's contents that repeat a value or fill a size, which are filled in memory across the seam");
            return found;
        }
        return awaitWalkNodes(lit->elems, check, bad);
    }
    case FnCallTag:
    case TypeLitTag:
    case FldAccessTag:
    {
        FnCallNode *call = (FnCallNode *)node;
        int found = awaitWalk(call->objfn, check, bad);
        found |= awaitWalkNodes(call->args, check, bad);
        return found;
    }
    // An index holding a seam is made first, and the place it indexes is
    // reached after the seam, as a plain path: what is indexed may not hold a
    // seam of its own, nor be reached through a call
    case ArrIndexTag:
    {
        FnCallNode *call = (FnCallNode *)node;
        int inbase = awaitWalk(call->objfn, check, bad);
        if (!awaitWalkNodes(call->args, 0, bad))
            return inbase;
        if (check) {
            awaitWalkNodes(call->args, check, bad);
            if (inbase) {
                // The seams of an index inside are made first (awaitChainLevels),
                // each kept in flight across the ones after it; only one in the
                // place's root, which no index makes, would come after this one
                int rootseam;
                awaitChainLevels(node, &rootseam);
                if (rootseam)
                    awaitReportNodes(call->args, "in the index of a place whose base holds an 'await' too", bad);
            }
            else if (!awaitIsPath(call->objfn))
                awaitLeftCall(call->objfn, "This place's base", bad);
        }
        return 1;
    }
    case CastTag:
    case IsTag:
        return awaitWalk(((CastNode *)node)->exp, check, bad);
    case DerefTag:
        return awaitWalk(((StarNode *)node)->vtexp, check, bad);
    case BorrowTag:
    case ArrayBorrowTag:
        return awaitWalk(((RefNode *)node)->vtexp, check, bad);
    // An allocation filled with an array's contents is made before they are
    case AllocateTag:
        if (node->flags & FlagAllocFill)
            return awaitWalkUnsplit(((RefNode *)node)->vtexp, check, bad,
                "in an array's contents an allocation is filled with, which would be held part filled across the seam");
        return awaitWalk(((RefNode *)node)->vtexp, check, bad);
    case NotLogicTag:
        return awaitWalk(((LogicNode *)node)->lexp, check, bad);
    case DestructTag:
        return awaitWalk(((DestructNode *)node)->exp, check, bad);
    case OrLogicTag:
    case AndLogicTag:
    {
        int found = awaitWalk(((LogicNode *)node)->lexp, check, bad);
        found |= awaitWalk(((LogicNode *)node)->rexp, check, bad);
        return found;
    }
    case NamedValTag:
        return awaitWalk(((NamedValNode *)node)->val, check, bad);
    case OfEntryTag: case FillEntryTag: case PairEntryTag: case EachEntryTag: case YieldEntryTag:
    {
        int found = awaitWalk(((EntryNode *)node)->first, check, bad);
        found |= awaitWalk(((EntryNode *)node)->val, check, bad);
        return found;
    }
    case RefCountTag:
        return awaitWalk(((RefCountNode *)node)->exp, check, bad);
    case HollowTag:
        return awaitWalk(((HollowNode *)node)->exp, check, bad);
    case DropFlagTag:
        return awaitWalk(((DropFlagNode *)node)->release, check, bad);
    case TempTag:
        return awaitWalk(((TempNode *)node)->exp, check, bad);
    default:
        return 0;
    }
}

// Where the last 'await' reported as not split stands: a value an array's
// contents repeat is copied for each element it fills, each copy an 'await'
// of its own at the one place in the source, reported once
static char *awaitReportedAt = NULL;

static void awaitReportIn(INode *node, char *why, uint32_t *bad) {
    if (node == NULL)
        return;
    switch (node->tag) {
    case AwaitTag:
    {
        AwaitNode *await = (AwaitNode *)node;
        if (await->seamno == 0) {
            await->seamno = UINT32_MAX;
            if (node->srcp != awaitReportedAt)
                errorMsgNode(node, ErrorUnbuiltAwait,
                    "'await' is not built here yet, so nothing is generated for it: it stands %s.", why);
            awaitReportedAt = node->srcp;
            ++*bad;
        }
        awaitReportIn(await->exp, why, bad);
        return;
    }
    case FnDclTag:
        return;
    case VarDclTag:
        awaitReportIn(((VarDclNode *)node)->value, why, bad); return;
    case BlockTag:
        awaitReportNodes(((BlockNode *)node)->stmts, why, bad); return;
    case IfTag:
        awaitReportNodes(((IfNode *)node)->condblk, why, bad); return;
    case BreakTag: case ContinueTag: case BlockRetTag: case ReturnTag:
        awaitReportIn(((BreakRetNode *)node)->exp, why, bad); return;
    case AssignTag:
        awaitReportIn(((AssignNode *)node)->lval, why, bad);
        awaitReportIn(((AssignNode *)node)->rval, why, bad);
        return;
    case SwapTag:
        awaitReportIn(((SwapNode *)node)->lval, why, bad);
        awaitReportIn(((SwapNode *)node)->rval, why, bad);
        return;
    case VTupleTag:
        awaitReportNodes(((TupleNode *)node)->elems, why, bad); return;
    case ArrayLitTag:
        awaitReportNodes(((ArrayNode *)node)->elems, why, bad); return;
    case FnCallTag: case TypeLitTag: case FldAccessTag: case ArrIndexTag:
        awaitReportIn(((FnCallNode *)node)->objfn, why, bad);
        awaitReportNodes(((FnCallNode *)node)->args, why, bad);
        return;
    case CastTag: case IsTag:
        awaitReportIn(((CastNode *)node)->exp, why, bad); return;
    case DerefTag:
        awaitReportIn(((StarNode *)node)->vtexp, why, bad); return;
    case BorrowTag: case ArrayBorrowTag: case AllocateTag:
        awaitReportIn(((RefNode *)node)->vtexp, why, bad); return;
    case NotLogicTag:
        awaitReportIn(((LogicNode *)node)->lexp, why, bad); return;
    case DestructTag:
        awaitReportIn(((DestructNode *)node)->exp, why, bad); return;
    case OrLogicTag: case AndLogicTag:
        awaitReportIn(((LogicNode *)node)->lexp, why, bad);
        awaitReportIn(((LogicNode *)node)->rexp, why, bad);
        return;
    case NamedValTag:
        awaitReportIn(((NamedValNode *)node)->val, why, bad); return;
    case OfEntryTag: case FillEntryTag: case PairEntryTag: case EachEntryTag: case YieldEntryTag:
        awaitReportIn(((EntryNode *)node)->first, why, bad);
        awaitReportIn(((EntryNode *)node)->val, why, bad);
        return;
    case RefCountTag:
        awaitReportIn(((RefCountNode *)node)->exp, why, bad); return;
    case HollowTag:
        awaitReportIn(((HollowNode *)node)->exp, why, bad); return;
    case DropFlagTag:
        awaitReportIn(((DropFlagNode *)node)->release, why, bad); return;
    case TempTag:
        awaitReportIn(((TempNode *)node)->exp, why, bad); return;
    default:
        return;
    }
}

int awaitWithin(INode *node) {
    uint32_t bad = 0;
    return awaitWalk(node, 0, &bad);
}

static int awaitAnyWithin(Nodes *nodes) {
    INode **nodesp;
    uint32_t cnt;
    if (nodes == NULL)
        return 0;
    for (nodesFor(nodes, cnt, nodesp)) {
        if (awaitWithin(*nodesp))
            return 1;
    }
    return 0;
}

// The place a chain of indexes, fields, dereferences, casts and borrows goes
// through next, inward; NULL at its root
static INode *awaitChainNext(INode *node) {
    switch (node->tag) {
    case ArrIndexTag:
    case FldAccessTag:
        return ((FnCallNode *)node)->objfn;
    case DerefTag:
        return ((StarNode *)node)->vtexp;
    case BorrowTag:
    case ArrayBorrowTag:
        return ((RefNode *)node)->vtexp;
    case CastTag:
        return (node->flags & FlagConvert) ? NULL : ((CastNode *)node)->exp;
    default:
        return NULL;
    }
}

Nodes *awaitChainLevels(INode *place, int *rootseam) {
    *rootseam = 0;
    // The indexes outward first as the chain is walked inward; the innermost
    // one holding a seam in its arguments is where the early part begins
    Nodes *outward = NULL;
    INode *node = place;
    INode *next;
    uint32_t lowest = 0;    // One past the innermost index holding a seam, in 'outward'
    while (1) {
        if (node->tag == ArrIndexTag) {
            if (outward == NULL)
                outward = newNodes(4);
            nodesAdd(&outward, node);
            if (awaitAnyWithin(((FnCallNode *)node)->args))
                lowest = outward->used;
        }
        next = awaitChainNext(node);
        if (next == NULL)
            break;
        node = next;
    }
    *rootseam = awaitWithin(node);
    if (lowest == 0)
        return NULL;
    Nodes *levels = newNodes(lowest);
    for (uint32_t i = lowest; i > 0; --i)
        nodesAdd(&levels, nodesGet(outward, i - 1));
    return levels;
}

// *********************
// Where a seam cuts inside a statement (await.h, awaitIsPath): what to the left
// of the 'await' is reached again after it
// *********************

// The actor's own handle made from a plain path: 'Page.self'(self)', which
// 'self.m()' and 'selfactor.m()' send m through
static int awaitIsHandle(INode *node) {
    if (node->tag != FnCallTag)
        return 0;
    FnCallNode *call = (FnCallNode *)node;
    if (!isNameUseNode(call->objfn) || call->args == NULL || call->args->used != 1)
        return 0;
    INode *dcl = ((NameUseNode *)call->objfn)->dclnode;
    return dcl && dcl->tag == FnDclTag && actorOfSelfFn((FnDclNode *)dcl) != NULL
        && awaitIsPath(nodesGet(call->args, 0));
}

int awaitIsPath(INode *node) {
    while (1) {
        if (isNameUseNode(node)) {
            INode *dcl = isExpNode(node) ? ((NameUseNode *)node)->dclnode : NULL;
            return dcl && (dcl->tag == VarDclTag || dcl->tag == ConstDclTag);
        }
        switch (node->tag) {
        case FldAccessTag:
            node = ((FnCallNode *)node)->objfn;
            break;
        case ArrIndexTag:
        {
            FnCallNode *index = (FnCallNode *)node;
            INode **nodesp;
            uint32_t cnt;
            // An index is a value read: a literal, or a plain path's value,
            // converted or not
            for (nodesFor(index->args, cnt, nodesp)) {
                INode *arg = *nodesp;
                while (arg->tag == CastTag)
                    arg = ((CastNode *)arg)->exp;
                if (arg->tag != ULitTag && !awaitIsPath(arg))
                    return 0;
            }
            node = index->objfn;
            break;
        }
        case DerefTag:
            node = ((StarNode *)node)->vtexp;
            break;
        case BorrowTag:
        case ArrayBorrowTag:
            node = ((RefNode *)node)->vtexp;
            break;
        case CastTag:
            if (node->flags & FlagConvert)
                return 0;
            node = ((CastNode *)node)->exp;
            break;
        // The actor's own handle; or a lock's guard, a new owner of what a
        // lock permission reaches that holds its lock (borrowLockPlace): a
        // borrow through it, '&mut *count', takes the lock after the seam
        case TempTag:
        {
            INode *exp = ((TempNode *)node)->exp;
            if (exp->tag == CastTag && (exp->flags & FlagLockAcquire)) {
                exp = ((CastNode *)exp)->exp;
                if (exp->tag != RefCountTag)
                    return 0;
                node = ((RefCountNode *)exp)->exp;
                break;
            }
            return awaitIsHandle(exp);
        }
        default:
            return 0;
        }
    }
}

int awaitReReached(INode *node) {
    INode *type = iexpGetTypeDcl(node);
    if (type == NULL || (type->tag != RefTag && type->tag != ArrayRefTag && type->tag != VirtRefTag)
        || itypeGetTypeDcl(((RefNode *)type)->region) != borrowRef)
        return 0;
    return awaitIsPath(node);
}

uint32_t awaitOrder(Nodes *nodes, uint32_t *order) {
    uint32_t cnt = nodes ? nodes->used : 0;
    uint32_t last = 0;  // One past the last operand holding a seam
    for (uint32_t i = cnt; i > 0; --i) {
        if (awaitWithin(nodesGet(nodes, i - 1))) {
            last = i;
            break;
        }
    }
    uint32_t pos = 0;
    for (uint32_t i = 0; i < last; ++i) {
        if (i + 1 == last || !awaitReReached(nodesGet(nodes, i)))
            order[pos++] = i;
    }
    uint32_t lead = pos;
    for (uint32_t i = 0; i + 1 < last; ++i) {
        if (awaitReReached(nodesGet(nodes, i)))
            order[pos++] = i;
    }
    for (uint32_t i = last; i < cnt; ++i)
        order[pos++] = i;
    return lead;
}

// The generator an 'await' steps is reached again after the seam, by the step
// taken once more: so it is a local or a parameter, or what one owns alone,
// which nothing else steps while this walk waits
static int awaitStepPlace(FnDclNode *fn, AwaitNode *node) {
    GenInfo *gen = yieldAny() ? yieldGenOf(fn) : NULL;
    INode *place = nodesGet(((FnCallNode *)node->exp)->args, 0);
    while (!isNameUseNode(place)) {
        switch (place->tag) {
        case FldAccessTag: place = ((FnCallNode *)place)->objfn; break;
        case DerefTag:
        {
            INode *type = iexpGetTypeDcl(((StarNode *)place)->vtexp);
            if (type && (type->tag == RefTag || type->tag == VirtRefTag)
                && itypeGetTypeDcl(((RefNode *)type)->region) != borrowRef
                && (permGetFlags(((RefNode *)type)->perm) & MayAlias))
                return 0;
            place = ((StarNode *)place)->vtexp;
            break;
        }
        case BorrowTag: case ArrayBorrowTag: place = ((RefNode *)place)->vtexp; break;
        case CastTag: place = ((CastNode *)place)->exp; break;
        default: return 0;
        }
    }
    INode *dcl = ((NameUseNode *)place)->dclnode;
    if (dcl == NULL || dcl->tag != VarDclTag || ((VarDclNode *)dcl)->scope == 0)
        return 0;
    // An actor's state is other messages' too; a generator's own 'self' is not
    return gen != NULL || ((VarDclNode *)dcl)->namesym != selfName;
}

static int awaitStepPlaces(FnDclNode *fn, Nodes *awaits) {
    INode **nodesp;
    uint32_t cnt;
    int ok = 1;
    for (nodesFor(awaits, cnt, nodesp)) {
        AwaitNode *node = (AwaitNode *)*nodesp;
        if (node->step && !awaitStepPlace(fn, node)) {
            errorMsgNode((INode *)node, ErrorStepPlace,
                "The generator an 'await' steps is reached again when the wait ends, so it is a local or a parameter, or what one of them alone owns ('Uni[..]'): not a field of the actor's state, which other messages reach meanwhile, nor anything shared or made by a call. Move it into a local first.");
            ok = 0;
        }
    }
    return ok;
}

// An async generator's body is left at an 'await' and entered again by a jump,
// and only what the frame keeps is there to find: no value an expression has
// made already. So an 'await' stands where nothing of its statement has been
// made before it
static void awaitGenWalk(INode *node, int clean, uint32_t *bad);

static void awaitGenNodes(Nodes *nodes, int clean, uint32_t *bad) {
    INode **nodesp;
    uint32_t cnt;
    if (nodes == NULL)
        return;
    for (nodesFor(nodes, cnt, nodesp))
        awaitGenWalk(*nodesp, clean, bad);
}

// The operands of one operation, made in the order written
static void awaitGenOperands(Nodes *nodes, int clean, uint32_t *bad) {
    INode **nodesp;
    uint32_t cnt;
    if (nodes == NULL)
        return;
    for (nodesFor(nodes, cnt, nodesp)) {
        awaitGenWalk(*nodesp, clean, bad);
        uint16_t tag = (*nodesp)->tag;
        if (tag != ULitTag && tag != FLitTag && tag != NilLitTag && tag != NullLitTag)
            clean = 0;
    }
}

static void awaitGenWalk(INode *node, int clean, uint32_t *bad) {
    if (node == NULL)
        return;
    switch (node->tag) {
    case AwaitTag:
        if (!clean) {
            errorMsgNode(node, ErrorGenFrame,
                "This 'await' follows a value its expression has made already, which the generator's frame does not keep while the body waits. Await into a variable first, and use the variable here.");
            ++*bad;
        }
        awaitGenWalk(((AwaitNode *)node)->exp, 1, bad);
        return;
    case FnCallTag: case TypeLitTag: case FldAccessTag: case ArrIndexTag:
    {
        FnCallNode *call = (FnCallNode *)node;
        awaitGenWalk(call->objfn, clean, bad);
        awaitGenOperands(call->args, clean, bad);
        return;
    }
    case VTupleTag:
        awaitGenOperands(((TupleNode *)node)->elems, clean, bad); return;
    case ArrayLitTag:
        awaitGenOperands(((ArrayNode *)node)->elems, clean, bad); return;
    case VarDclTag:
        awaitGenWalk(((VarDclNode *)node)->value, clean, bad); return;
    case BlockTag:
        awaitGenNodes(((BlockNode *)node)->stmts, clean, bad); return;
    case IfTag:
        awaitGenNodes(((IfNode *)node)->condblk, clean, bad); return;
    case BreakTag: case ContinueTag: case BlockRetTag: case ReturnTag:
        awaitGenWalk(((BreakRetNode *)node)->exp, clean, bad); return;
    case YieldTag:
        awaitGenWalk(((YieldNode *)node)->exp, clean, bad); return;
    case AssignTag:
        awaitGenWalk(((AssignNode *)node)->rval, clean, bad);
        awaitGenWalk(((AssignNode *)node)->lval, 0, bad);
        return;
    case SwapTag:
        awaitGenWalk(((SwapNode *)node)->lval, 0, bad);
        awaitGenWalk(((SwapNode *)node)->rval, 0, bad);
        return;
    case CastTag: case IsTag:
        awaitGenWalk(((CastNode *)node)->exp, clean, bad); return;
    case DerefTag:
        awaitGenWalk(((StarNode *)node)->vtexp, clean, bad); return;
    case BorrowTag: case ArrayBorrowTag: case AllocateTag:
        awaitGenWalk(((RefNode *)node)->vtexp, clean, bad); return;
    case NotLogicTag:
        awaitGenWalk(((LogicNode *)node)->lexp, clean, bad); return;
    case OrLogicTag: case AndLogicTag:
        awaitGenWalk(((LogicNode *)node)->lexp, clean, bad);
        awaitGenWalk(((LogicNode *)node)->rexp, clean, bad);
        return;
    case DestructTag:
        awaitGenWalk(((DestructNode *)node)->exp, clean, bad); return;
    case NamedValTag:
        awaitGenWalk(((NamedValNode *)node)->val, clean, bad); return;
    case OfEntryTag: case FillEntryTag: case PairEntryTag: case EachEntryTag: case YieldEntryTag:
        awaitGenWalk(((EntryNode *)node)->first, 0, bad);
        awaitGenWalk(((EntryNode *)node)->val, 0, bad);
        return;
    case RefCountTag:
        awaitGenWalk(((RefCountNode *)node)->exp, clean, bad); return;
    case HollowTag:
        awaitGenWalk(((HollowNode *)node)->exp, clean, bad); return;
    case DropFlagTag:
        awaitGenWalk(((DropFlagNode *)node)->release, clean, bad); return;
    case TempTag:
        awaitGenWalk(((TempNode *)node)->exp, clean, bad); return;
    default:
        return;
    }
}

int awaitGenCheck(FnDclNode *fn, Nodes *awaits) {
    INode **nodesp;
    uint32_t cnt;
    Nodes *unbuilt = NULL;
    for (nodesFor(awaits, cnt, nodesp)) {
        AwaitNode *node = (AwaitNode *)*nodesp;
        if (!awaitParks(node) || node->par) {
            if (unbuilt == NULL)
                unbuilt = newNodes(4);
            nodesAdd(&unbuilt, (INode *)node);
        }
    }
    if (unbuilt) {
        awaitReportSeams(unbuilt, 1);
        return 0;
    }
    uint32_t bad = 0;
    awaitGenWalk(fn->value, 1, &bad);
    return bad == 0 && awaitStepPlaces(fn, awaits);
}

void awaitSplitOrReport(FnDclNode *fn, Nodes *awaits) {
    if (!awaitIsMessage(fn)) {
        awaitReportUnbuilt(awaits);
        return;
    }
    INode **nodesp;
    uint32_t cnt;
    // What is awaited is a behaviour returning a value, an operation or a
    // future, whose answer calls the second half; any other 'await' waits for
    // nothing, and is refused, unless '--await-direct', for tests, builds it
    Nodes *unbuilt = NULL;
    for (nodesFor(awaits, cnt, nodesp)) {
        AwaitNode *node = (AwaitNode *)*nodesp;
        if (!awaitParks(node) && !awaitDirect) {
            if (unbuilt == NULL)
                unbuilt = newNodes(4);
            nodesAdd(&unbuilt, (INode *)node);
        }
    }
    if (unbuilt) {
        awaitReportSeams(unbuilt, 1);
        return;
    }
    uint32_t bad = 0;
    awaitWalk(fn->value, 1, &bad);
    if (bad || !awaitStepPlaces(fn, awaits))
        return;
    // Each seam numbered in the order written, and each lock's guard a seam
    // gives back followed by a flag (VarSeamHeld): the code after the seam
    // reaches the guard's scope's end too
    uint32_t seamno = 0;
    for (nodesFor(awaits, cnt, nodesp)) {
        AwaitNode *node = (AwaitNode *)*nodesp;
        node->seamno = ++seamno;
        for (uint32_t i = 0; i < node->nseamvars; ++i) {
            SeamVar *sv = &node->seamvars[i];
            if ((sv->flags & SeamGuard) && !(sv->flags & SeamTemp))
                sv->var->flowtempflags |= VarSeamHeld;
        }
    }
    awaitSplitAdd(fn, awaits);
}
