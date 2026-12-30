/** Handling for function/method calls
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"

#include <assert.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

// The call fnCallTypeCheck is checking and the type its value is wanted as.
// A generic method, or a generic picked out of an overload set, that the call
// names takes the type arguments its values leave unsaid from it
// (genericMethodInstance, genericSubstitute). Keyed to the node, so a call made
// on the way to lowering this one never reads the expectation of another.
static FnCallNode *fnCallExpectNode = NULL;
static INode *fnCallExpectType = NULL;

static INode *fnCallExpectFor(FnCallNode *node) {
    return node == fnCallExpectNode && fnCallExpectType ? fnCallExpectType : unknownType;
}

// Create a function call node
FnCallNode *newFnCallNode(INode *fn, int nnodes) {
    FnCallNode *node;
    newNode(node, FnCallNode, FnCallTag);
    node->vtype = unknownType;  // Will be overridden by return type
    node->objfn = fn;
    node->methfld = NULL;
    node->args = nnodes == 0? NULL : newNodes(nnodes);
    return node;
}

// Create new fncall node, prefilling method, self, and creating room for nnodes args
// These three are the only way an operator application is built, so each marks the
// node FlagOperator: a member access by name builds the same shape and must stay
// distinguishable from it.
FnCallNode *newFnCallOpname(INode *obj, Name *opname, int nnodes) {
    FnCallNode *node = newFnCallNode(obj, nnodes);
    node->flags |= FlagOperator;
    node->methfld = (INode*)newMemberUseNode(opname);
    return node;
}

FnCallNode *newFnCallOp(INode *obj, char *op, int nnodes) {
    FnCallNode *node = newFnCallNode(obj, nnodes);
    node->flags |= FlagOperator;
    node->methfld = (INode*)newMemberUseNode(nametblFind(op, strlen(op)));
    return node;
}

FnCallNode *newFnCallOpnameLower(INode *oldnode, INode *obj, Name *opname, int nnodes) {
    FnCallNode *node = newFnCallNode(obj, nnodes);
    node->flags |= FlagOperator;
    inodeLexCopy((INode*)node, oldnode);
    node->methfld = (INode*)newMemberUseNode(opname);
    inodeLexCopy((INode*)node->methfld, oldnode);
    return node;
}

FnCallNode *newFnCallLower(INode *oldnode, INode *obj, int nnodes) {
    FnCallNode *node = newFnCallNode(obj, nnodes);
    inodeLexCopy((INode*)node, oldnode);
    return node;
}

// Clone fncall
INode *cloneFnCallNode(CloneState *cstate, FnCallNode *node) {
    FnCallNode *newnode;
    newnode = memAllocBlk(sizeof(FnCallNode));
    memcpy(newnode, node, sizeof(FnCallNode));
    // Expanding a macro, 'srcFile()' and 'srcLine()' written in its body answer
    // where the macro is used, as 'file!()' and 'line!()' do in a Rust macro:
    // that is how 'assertDebug' reports its caller's line. The place is the
    // outermost use (macroSrcSite); its arguments keep their own (cloneNode)
    if (cstate->srcsite && intrinsicSrcKind((INode*)node))
        copyNodeLex(newnode, cstate->srcsite);
    // Read before the receiver is cloned, since cloning is what substitutes the
    // use site's expression for 'self'
    if (cstate->selfparm && nameUseNames(node->objfn, GenVarDclTag)
        && ((NameUseNode*)node->objfn)->dclnode == cstate->selfparm)
        newnode->flags |= FlagSelfRecv;
    newnode->objfn = cloneNode(cstate, node->objfn);
    if (node->args) {
        int errs = errors;
        newnode->args = cloneFieldEachArgs(cstate, node->args);
        if (errors != errs)
            newnode->flags |= FlagEachFailed;
    }
    newnode->methfld = cloneNode(cstate, node->methfld);

    // Inside a generic type's braces its bare name is the instance being cloned,
    // and the clone maps the generic to it (genericReserve). Given type arguments
    // it is the generic again: 'Box[i32]' inside 'Box[T]' is another instance,
    // and 'Box[T]' is this one, both reached through the memo. A bare use with a
    // value list -- 'Mb.No[]', 'Box[v]' -- stays mapped: it builds this instance.
    // A generic module's instance maps a generic type it declares to the
    // instance's copy, which is still generic and is what its instances are
    // made from (cloneStructNode), so that use stays mapped too.
    if (isNameUseNode(node->objfn) && isNameUseNode(newnode->objfn)) {
        INode *generic = ((NameUseNode*)node->objfn)->dclnode;
        if (generic && generic != ((NameUseNode*)newnode->objfn)->dclnode
            && ((generic->tag == StructTag && ((StructNode*)generic)->genericinfo && !cstate->modinst)
                || (generic->tag == ModuleTag && ((ModuleNode*)generic)->genericinfo))
            // A number parameter's brackets, 'Buf[N]', hold no type: they are
            // its arguments all the same
            && (fnCallHasTypeArgs(newnode)
                || (generic->tag == StructTag && (newnode->flags & FlagIndex) && !(newnode->flags & FlagCtorParen)
                    && genericHasValueParm(((StructNode*)generic)->genericinfo))))
            ((NameUseNode*)newnode->objfn)->dclnode = generic;
    }
    return (INode *)newnode;
}

// Does this call give type arguments -- 'Box[i32]', 'Mb.No[T]' -- rather than
// values? A generic's type argument list is recognized as genericSubstitute
// recognizes it, by any argument that is a type, or a type parameter not yet
// substituted.
int fnCallHasTypeArgs(FnCallNode *node) {
    if (node->args == NULL)
        return 0;
    INode **argsp;
    uint32_t cnt;
    for (nodesFor(node->args, cnt, argsp)) {
        if (*argsp && (isTypeNode(*argsp) || nameUseNames(*argsp, GenVarDclTag) || genericAssocPathIs(*argsp)))
            return 1;
    }
    return 0;
}

// Serialize function call node
void fnCallPrint(FnCallNode *node) {
    INode **nodesp;
    uint32_t cnt;
    // A construction, 'Point(1, 2)', names its type until type check
    // lowers it to its declared 'init''s call, whose type it then has
    // 'trynew' holds the bound 'Option' in its methfld until type check
    if (node->flags & FlagNew) {
        inodeFprint((node->flags & FlagTryNew) ? "trynew " : "new ");
        inodePrintNode(nameUseNames(node->objfn, FnDclTag) ? node->vtype : node->objfn);
        if (node->args == NULL)
            inodeFprint("()");
    }
    else
        inodePrintNode(node->objfn);
    if (node->methfld && !(node->flags & FlagTryNew)) {
        inodeFprint(".");
        inodePrintNode((INode*)node->methfld);
    }
    if (node->args) {
        inodeFprint(node->tag==ArrIndexTag? "[" : "(");
        for (nodesFor(node->args, cnt, nodesp)) {
            inodePrintNode(*nodesp);
            if (cnt > 1)
                inodeFprint(", ");
        }
        inodeFprint(node->tag == ArrIndexTag ? "]" : ")");
    }
}

// Whether a declaration is a method, or an overload name one of whose
// candidates is. An enum's method over the whole enum ('self: &Lamp') is a
// function of its own, not a template, so naming it is naming a function
static int fnCallNamesTemplateMethod(INode *dcl, int wholeenum) {
    if (dcl->tag == FnDclTag)
        return (dcl->flags & FlagMethFld) != 0 && (wholeenum || !structIsWholeEnumMethod(dcl));
    if (dcl->tag != FnOverloadDclTag)
        return 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(((FnOverloadDclNode*)dcl)->overloads, cnt, nodesp)) {
        if (((*nodesp)->flags & FlagMethFld) && (wholeenum || !structIsWholeEnumMethod(*nodesp)))
            return 1;
    }
    return 0;
}

static int fnCallNamesMethod(INode *dcl) {
    return fnCallNamesTemplateMethod(dcl, 0);
}

static void fnCallVariantReceiver(FnCallNode *node);

// Whether 'mod' is 'outer' or a submodule within it, at any depth
static int fnCallInsideModule(ModuleNode *mod, ModuleNode *outer) {
    for (INode *node = (INode*)mod; node && node->tag == ModuleTag; node = ((ModuleNode*)node)->dclinfo.owner) {
        if (node == (INode*)outer)
            return 1;
    }
    return 0;
}

// A '.' whose left side names a namespace is a path through it, not an access
// to a value: 'math3d.Point3', 'Tally.make(1)', 'Tally.made'. The parser cannot
// tell the two apart, so the decision is made here, as soon as the base name is
// bound, and what it binds to is the whole of the test -- a module or a type is
// a namespace, anything else is a receiver.
//
// The member is looked up in that namespace and the hop disappears: with no
// arguments the node becomes the bound name, and with arguments it becomes a
// plain call of it. Either way the shape handed on is the one an unqualified
// name of the same declaration would have produced, so nothing downstream
// learns that a path was written -- except FlagQualified, which the two
// implicit-'self' lowerings ask.
//
// It has to happen here rather than in type check, because name resolution
// itself asks isTypeNode of an operand: '&mut mymod.Gadget' and
// '(mymod.A, mymod.B)' are settled by refNameRes and ttupleNameRes, which run
// after this and need a resolved type name to look at.
//
// Returns 1 when the node was replaced outright, so the caller stops.
static int fnCallNameResPath(NameResState *pstate, FnCallNode **nodep) {
    FnCallNode *node = *nodep;

    // An operator, a tuple index, or a call with no member name is never a path
    if (node->methfld == NULL || !isNameUseNode(node->methfld) || (node->flags & FlagOperator))
        return 0;
    // 'Lamp.Red.get()', 'Pending.Waiting[i64].key()': a method called through an empty
    // variant's name is called on that variant constructed
    if (node->args != NULL)
        fnCallVariantReceiver(node);
    if (!isNameUseNode(node->objfn))
        return 0;
    INode *basedcl = nameUseGetDcl((NameUseNode*)node->objfn);
    if (basedcl == NULL)
        return 0;
    Namespace *namespace;
    // A generic module has no members of its own to reach: each instance has
    // its copy, the only one compiled, so a path through it names the instance,
    // 'stack[i64].push' -- which is collapsed at type check, once it exists
    // (fnCallModuleInstancePath). Inside its own body its bare name means the
    // instance being defined, as a generic type's does, and the clone points
    // the member at the instance's -- in the body of a submodule of it too,
    // which is instantiated with it
    if (basedcl->tag == ModuleTag && ((ModuleNode*)basedcl)->genericinfo
        && !fnCallInsideModule(pstate->mod, (ModuleNode*)basedcl)) {
        errorMsgNode(node->objfn, ErrorGenModBare,
            "%s is a generic module: its members belong to each instance, named with type arguments as %s[...].%s.",
            &inodeGetName(basedcl)->namestr, &inodeGetName(basedcl)->namestr,
            &((NameUseNode*)node->methfld)->namesym->namestr);
        return 0;
    }
    if (basedcl->tag == ModuleTag)
        namespace = &((ModuleNode*)basedcl)->namespace;
    else if (basedcl->tag == StructTag)
        namespace = &((StructNode*)basedcl)->namespace;
    else if (basedcl->tag == ModTraitTag)
        namespace = &((ModTraitNode*)basedcl)->namespace;
    else
        return 0;  // a value: this '.' is a member access, and type check binds it

    NameUseNode *member = (NameUseNode*)node->methfld;
    member->dclnode = namespaceFind(namespace, member->namesym);
    // An enum that extends another holds its copies of the base's variants only
    // once it is resolved, which may not have happened yet. Asked only for a name
    // not found: a variant the enum declares is bound at parse, and demanding
    // the enum for it would close a cycle through a base variant that names it.
    int complete = 1;
    if (member->dclnode == NULL && basedcl->tag == StructTag) {
        complete = structEnumDemandSet(pstate, (StructNode*)basedcl);
        member->dclnode = namespaceFind(namespace, member->namesym);
    }
    // An actor's name is its handle, and its braces' members are the state's. A
    // const of them belongs to the actor (it has no storage and nothing to share
    // across workers, which is why a static is refused there), so it is reached
    // through the actor's name: 'Meter.limit'
    if (member->dclnode == NULL && basedcl->tag == StructTag) {
        ActorInfo *actor = actorOfHandle(basedcl);
        INode *astate = actor ? namespaceFind(&actor->state->namespace, member->namesym) : NULL;
        if (astate && astate->tag == ConstDclTag)
            member->dclnode = astate;
    }
    if (member->dclnode == NULL && !complete) {
        errorMsgNode((INode*)member, ErrorCircular,
            "%s is not complete until this is resolved, so its variants cannot be named here: each depends on the other.",
            &inodeGetName(basedcl)->namestr);
        return 0;
    }
    if (member->dclnode == NULL) {
        errorMsgNode((INode*)member, ErrorUnkName,
            "The name %s does not refer to a declared name", &member->namesym->namestr);
        return 0;
    }
    member->flags |= FlagQualified;
    // What the path reaches is marked as a bare name's would be, since
    // nameUseNameRes returns at once for a use that arrives bound
    nameUseMarkExpandReached(pstate, member);

    nameUseLifeCheck(member);

    // A private name belongs to the module that declares it, and naming a path
    // through that module reaches past it. Refusing it here is what
    // mod-namespaces.html says, and is also the only answer generation can honour:
    // it emits no symbol for a private declaration of a module whose bodies
    // this compile does not generate, so the call site would otherwise be left
    // with nothing to call. A private candidate selected through a *public*
    // overload name is untouched by this, because the program never names it.
    //
    // A type's own namespace is measured by the module that owns the type, so
    // 'modulesyms.Gadget.make' is judged against modulesyms, one hop back.
    //
    // The declaration stays attached after the diagnostic: it is the one the
    // program asked for, and leaving the use unresolved would only hand the
    // next pass a null to trip over.
    ModuleNode *qualmod = dclInfoGetModule(basedcl);
    // A module's init and final are run by the program, once, whatever their
    // visibility and whichever module names them, its own included. That answer
    // comes first: a private one's remedy is not to make it public
    int lifecycle = basedcl->tag == ModuleTag && nameUseLifecycleNamed(member);
    if (!lifecycle && qualmod && qualmod != pstate->mod && inodeIsPrivate(member->dclnode))
        errorMsgNode((INode*)member, ErrorNotPublic,
            "%s is private to its module and may not be named from outside it.",
            &member->namesym->namestr);

    // A method of a trait or an enum is a template: each implementer or variant
    // owns a clone of it, and the abstraction's own copy is never generated
    // (genlGlobalSyms), so a path naming it called or borrowed a null. A static
    // function is the abstraction's own and is reached exactly this way. An
    // overload name is refused when a call through it could select a method.
    if (basedcl->tag == StructTag && (basedcl->flags & TraitType)
        && fnCallNamesMethod(member->dclnode))
        errorMsgNode((INode*)member, ErrorAbstractMeth,
            "%s names a method of %s, which has no code of its own for it: each implementer or variant has its own copy. Call it on a value, or name it through a type that has it.",
            &member->namesym->namestr, &inodeGetName(basedcl)->namestr);
    // A module trait's members are all templates in the same way: a requirement
    // has no body, and each module conforming to the trait owns and generates
    // its own copy of a default, function or global
    if (basedcl->tag == ModTraitTag)
        errorMsgNode((INode*)member, ErrorAbstractMeth,
            "%s names a member of module trait %s, which has no code or storage of its own for it: each module conforming to it has its own. Name it through such a module.",
            &member->namesym->namestr, &inodeGetName(basedcl)->namestr);

    if (node->args == NULL) {
        // A path that is a value term by itself, 'Lamp.Red', stays one
        *((INode**)nodep) = (INode*)member;
        if (node->flags & FlagValueTermCall)
            fnCallVariantTermNameRes(pstate, (INode**)nodep);
        return 1;
    }
    node->objfn = (INode*)member;
    node->methfld = NULL;
    return 0;
}

static StructNode *fnCallVariantNamed(INode *node);

// 'stack[i64].make': what a member named through an instance of a generic
// module is, as the generic declares it -- each instance holds a copy of every
// declaration of its generic -- or NULL when 'node' names no member that way
static INode *fnCallGenModMember(INode *path) {
    if (path == NULL || path->tag != FnCallTag)
        return NULL;
    FnCallNode *node = (FnCallNode*)path;
    if (node->methfld == NULL || !isNameUseNode(node->methfld) || node->args != NULL
        || (node->flags & (FlagIndex | FlagOperator)) || node->objfn == NULL || node->objfn->tag != FnCallTag)
        return NULL;
    FnCallNode *inst = (FnCallNode*)node->objfn;
    if (!(inst->flags & FlagIndex) || inst->methfld != NULL || !isNameUseNode(inst->objfn))
        return NULL;
    INode *generic = nameUseGetDcl((NameUseNode*)inst->objfn);
    if (generic == NULL || generic->tag != ModuleTag || ((ModuleNode*)generic)->genericinfo == NULL)
        return NULL;
    return namespaceFind(&((ModuleNode*)generic)->namespace, ((NameUseNode*)node->methfld)->namesym);
}

// Is this a call of a type, 'Point(1, 2)', 'List[i32](100)', 'Rc[mut, Node](1)': a
// construction, which the type's name with parentheses is for every type? A call
// with no member and not an index or an operator, whose callee is a type: a
// struct, an alias of a type, a generic struct with or without its type
// arguments, an owner of a region. A variant's construction is a call of a type
// too, and is its own (fnCallVariantCall). Not met at name resolution, where a
// generic parameter's use is not yet a type, 'T(1)' says so at type check.
int fnCallIsTypeCall(FnCallNode *node) {
    if (node->tag != FnCallTag || node->methfld != NULL || node->args == NULL
        || (node->flags & (FlagIndex | FlagOperator | FlagNew)))
        return 0;
    INode *callee = node->objfn;
    if (callee == NULL)
        return 0;
    // 'Some[i32](5)': a generic variant given its type arguments
    INode *head = callee;
    if (callee->tag == FnCallTag && (callee->flags & FlagIndex) && ((FnCallNode*)callee)->methfld == NULL
        && !(callee->flags & FlagRange))
        head = ((FnCallNode*)callee)->objfn;
    if (fnCallVariantNamed(head))
        return 0;
    return isTypeNode(callee);
}

// Mark a call of a type as the construction it is. It stands at the type's name,
// where 'new' stood, so what is reported of the construction is reported there
// (a call is otherwise at its parenthesis).
void fnCallMarkConstruction(FnCallNode *node) {
    INode *start = node->objfn;
    while (start->tag == FnCallTag && ((FnCallNode*)start)->objfn != NULL)
        start = ((FnCallNode*)start)->objfn;
    // In a generic's instance the type may be a type argument ('T(x)' with T
    // given as 'Two'), whose copy stands where the instance was written, not
    // where the generic's body builds the value: that construction keeps its
    // own place, and the instance is named by the "as instantiated by" note
    if (!(isNameUseNode(start) && (start->flags & FlagInstArg)))
        inodeLexCopy((INode*)node, start);
    node->flags |= FlagNew;
}

// The contents of a '<-' after a call of a type are lowered as a construction's
// are (contentsLower), blocks nesting the entries' scopes once more than for a
// receiver that is no construction. The parser guessed from the shape alone
// (parseIsConstruction); the callee says.
static void fnCallAppendNestNameRes(FnCallNode *node) {
    if (!(node->flags & FlagOpAssgn) || node->methfld == NULL || !isNameUseNode(node->methfld)
        || ((NameUseNode*)node->methfld)->namesym != lessDashName || node->args == NULL || node->args->used != 1
        || node->objfn->tag != FnCallTag || (node->objfn->flags & (FlagNew | FlagIndex | FlagOperator)))
        return;
    FnCallNode *recv = (FnCallNode*)node->objfn;
    if (recv->methfld != NULL || recv->args == NULL)
        return;
    // A generic parameter called, 'T() <- ...', is a construction once it is a type.
    // A macro parameter is the same node kind and is counted the same way, which is
    // right: 'mk() <- ...' is valid only where 'mk' stands for a type (a construction,
    // 'build(List[i32])'); for a function or a value the call's result is no lval and
    // '<-' is refused exactly as when written without the macro, so the nesting never
    // reaches generation for it
    uint16_t nest = nameUseNames(recv->objfn, GenVarDclTag) ? 2 : 1;
    INode *entries = nodesGet(node->args, 0);
    if (entries->tag == EachEntryTag)
        ((EntryNode*)entries)->nest = nest;
    else if (entries->tag == VTupleTag) {
        INode **elemp;
        uint32_t cnt;
        for (nodesFor(((TupleNode*)entries)->elems, cnt, elemp))
            if ((*elemp)->tag == EachEntryTag)
                ((EntryNode*)*elemp)->nest = nest;
    }
}

// A construction is a type's name with parentheses, wherever the type is
// allocated: the call of a type is marked here as the construction it is
// (FlagNew), for everything between here and generation to ask the one question.
// 'new' is written only before a DYNAMIC region, a region whose state is a value,
// 'new a[Node](1)' (typeLitNewNamesRegionValue); before a type it is refused, and
// the word is then taken as not written, so the call goes on as the construction
// it names and the program reports nothing more of it. 'trynew' is a
// construction of its own.
static void fnCallConstructNameRes(FnCallNode *node) {
    if (node->flags & FlagNew) {
        if ((node->flags & FlagTryNew) || typeLitNewNamesRegionValue(node->objfn))
            return;
        errorMsgNode((INode*)node, ErrorNewNotRegion,
            "'new' takes a dynamic region, a value such as an arena: 'new a[Node](1)'. This is a type.");
        node->flags &= ~FlagNew;
    }
    if (fnCallIsTypeCall(node))
        fnCallMarkConstruction(node);
}

// The parser holds the lifetimes written after a path, 'ir.Compile['=c]', on
// the path's last name (parseLifeHolder), which the collapsed path keeps. Only a
// path through a module or a type collapses to a name: through a value, or a
// generic parameter, the lifetimes name nothing and are refused.
static void fnCallPathLifeCheck(FnCallNode *node) {
    if (node->methfld == NULL || !isNameUseNode(node->methfld))
        return;
    NameUseNode *member = (NameUseNode*)node->methfld;
    if (member->lifeuse == NULL)
        return;
    INode *base = node->objfn;
    // A generic module's instance, 'stack[i64].Cursor'
    int instance = base->tag == FnCallTag && (base->flags & FlagIndex) && ((FnCallNode*)base)->methfld == NULL;
    if (instance)
        base = ((FnCallNode*)base)->objfn;
    if (isNameUseNode(base)) {
        INode *basedcl = nameUseGetDcl((NameUseNode*)base);
        // A base name that is not declared has been reported
        if (basedcl == NULL || basedcl->tag == ModuleTag
            || (!instance && (basedcl->tag == StructTag || basedcl->tag == ModTraitTag)))
            return;
    }
    errorMsgNode(member->lifeuse->at, ErrorLifetimeArgs, "Lifetimes are named on a struct's use by its name: 'Cursor['a]'.");
    member->lifeuse = NULL;
}

// Name resolution on 'fncall'
// - If node is indexing on a type, retag node as a typelit
// Note: this never name resolves .methfld, which is handled in type checking --
// except for a member that turns out to be a namespace hop, which is this
// pass's to bind (fnCallNameResPath)
void fnCallNameRes(NameResState *pstate, FnCallNode **nodep) {
    FnCallNode *node = *nodep;
    INode **argsp;
    uint32_t cnt;

    // 'xs.parallel().sum()': a reduction called on a parallel view is a call of the
    // actors package's function, made once its parts are resolved (pareach.c)
    int reduction = parallelReduceIs(node);

    // Name resolve objfn so we know what it is to vary subsequent processing
    inodeNameRes(pstate, &node->objfn);

    fnCallPathLifeCheck(node);

    // 'C.Cursor': an associated type that a bound of the type parameter C
    // declares, resolved in each instance (generic.c)
    if (genericAssocPathNameRes(pstate, nodep))
        return;

    // A '.' through a module or a type is a path, and collapses here
    if (fnCallNameResPath(pstate, nodep))
        return;
    node = *nodep;

    // A call of a type is a construction; 'new' is written before a dynamic region only
    fnCallConstructNameRes(node);
    fnCallAppendNestNameRes(node);

    // What stands in brackets after a type or a generic is type arguments, so a
    // name there is never an empty variant's construction, 'Array[Lamp.Red, 4]';
    // after a value it is an index, and one is, 'counts[Lamp.Red]'. A member
    // named through an instance of a generic module, 'stack[i64].make[f64]', is
    // collapsed only at type check, and is read here as its generic declares it.
    INode *instmember = node->args && (node->flags & FlagIndex) && node->methfld == NULL
        ? fnCallGenModMember(node->objfn) : NULL;
    if (instmember && (instmember->tag == StructTag || genericGetInfo(instmember) != NULL
            || (instmember->tag == MacroDclTag && macroSetTypeParms((MacroDclNode*)instmember)))) {
        for (nodesFor(node->args, cnt, argsp)) {
            if ((*argsp)->tag == NameUseTag)
                (*argsp)->flags &= ~FlagValueTermName;
            else if ((*argsp)->tag == FnCallTag)
                (*argsp)->flags &= ~FlagValueTermCall;
        }
    }
    if (node->args && (node->flags & FlagIndex) && node->methfld == NULL && isNameUseNode(node->objfn)) {
        INode *calleedcl = nameUseGetDcl((NameUseNode*)node->objfn);
        if (calleedcl && (isTypeNode(node->objfn) || genericGetInfo(calleedcl) != NULL
                || (calleedcl->tag == MacroDclTag && macroSetTypeParms((MacroDclNode*)calleedcl)))) {
            for (nodesFor(node->args, cnt, argsp)) {
                if ((*argsp)->tag == NameUseTag)
                    (*argsp)->flags &= ~FlagValueTermName;
                else if ((*argsp)->tag == FnCallTag)
                    (*argsp)->flags &= ~FlagValueTermCall;
            }
        }
    }

    // Type arguments are given by position, 'id[i32](3)': a generic's parameters
    // are not matched to names, so 'id[T: i32]' is refused here, once, rather than
    // reaching type check as a value no type can be read from
    if (node->args && (node->flags & FlagIndex) && node->methfld == NULL && isNameUseNode(node->objfn)) {
        INode *genericdcl = nameUseGetDcl((NameUseNode*)node->objfn);
        // A generic struct's brackets may be its literal, 'Pair[a: 1, b: 2.0]', so
        // only a generic function's brackets are all type arguments
        if (genericdcl && genericdcl->tag == FnDclTag && genericGetInfo(genericdcl) != NULL) {
            for (nodesFor(node->args, cnt, argsp)) {
                if ((*argsp)->tag != NamedValTag)
                    continue;
                errorMsgNode(*argsp, ErrorNamedArg,
                    "Type arguments are not named; give the type, such as `id[i32](3)`. Only a struct's implicit init, such as `Point(x: 1)`, takes values by name.");
                node->vtype = errorType;
                return;
            }
        }
    }

    // Name resolve arguments/statements
    if (node->args) {
        for (nodesFor(node->args, cnt, argsp))
            inodeNameRes(pstate, argsp);
    }
    // A generic type's argument is a number or a value parameter alone,
    // 'Ring[T, N]': 'Ring[T, N + 1]' is refused, as 'Array[T, N + 1]' is
    if (node->args && (node->flags & FlagIndex) && !(node->flags & FlagCtorParen) && node->methfld == NULL
        && isNameUseNode(node->objfn)) {
        INode *typedcl = nameUseGetDcl((NameUseNode*)node->objfn);
        if (typedcl && typedcl->tag == StructTag && typedcl != (INode*)arrayTypeDcl
            && typedcl != (INode*)vectorTypeDcl && ((StructNode*)typedcl)->genericinfo) {
            for (nodesFor(node->args, cnt, argsp)) {
                if (((*argsp)->tag == FnCallTag && ((*argsp)->flags & FlagIndex))
                    || isNameUseNode(*argsp) || !genericMentionsValueParm(*argsp))
                    continue;
                errorMsgNode(*argsp, ErrorGenValueArith,
                    "A type's number argument is a number or a value parameter alone, 'Ring[T, N]'. Arithmetic over a value parameter in a type, like this one, is not supported.");
                node->vtype = errorType;
                return;
            }
        }
    }
    // In a macro's body, '+=' or '<-' on a plain parameter is refused here
    if (node->flags & FlagOpAssgn)
        macroChangeNameRes(node->objfn, node->objfn, MacroChangeInPlace);

    if (reduction) {
        parallelReduceNameRes(pstate, nodep);
        return;
    }
    // '(lo < hi).parallel()': a number range has no view yet, and is refused with the reason
    if (parallelRangeIs(node)) {
        parallelRangeNameRes(pstate, nodep);
        return;
    }

    // 'Array[f32, 3]' is the array type, lowered here rather than at type check
    // because name resolution's own type-or-value votes ask isTypeNode of it.
    // 'Array[T]' with the element alone is the body of a run-time length, the
    // generic struct core declares: an ordinary instance, not lowered here.
    if ((node->flags & FlagIndex) && node->methfld == NULL
        && isNameUseNode(node->objfn) && nameUseGetDcl((NameUseNode*)node->objfn) == (INode*)arrayTypeDcl
        && !(arrayTypeDcl->genericinfo != NULL && !(node->flags & FlagRange)
            && node->args != NULL && node->args->used == 1))
        arrayTypeLower(pstate, (INode**)nodep);

    // 'Vector[f32, 4]' is the SIMD vector type, lowered here for the same reason
    else if ((node->flags & FlagIndex) && node->methfld == NULL
        && isNameUseNode(node->objfn) && nameUseGetDcl((NameUseNode*)node->objfn) == (INode*)vectorTypeDcl)
        vectorTypeLower(pstate, (INode**)nodep);

    // 'None[i32]' standing as a value term constructs that empty variant
    if ((*nodep)->tag == FnCallTag && ((*nodep)->flags & FlagValueTermCall))
        fnCallVariantTermNameRes(pstate, (INode**)nodep);
}

// Is an lval operator's receiver already a reference? Then it is passed as it
// is, the way a named method call takes a reference receiver, rather than
// borrowed again into a reference to a reference.
static int fnCallIsRefReceiver(INode *objtype) {
    return objtype->tag == RefTag || objtype->tag == VirtRefTag || objtype->tag == ArrayRefTag;
}

// The type an operator-assign looks its operator up on: the receiver's own
// type, or, when the receiver is a reference, the type it refers to. NULL when
// neither declares methods, and the operator-assign lowering does not own the call.
static INode *fnCallOpAssgnMethodType(INode *objtype) {
    if (objtype->tag == RefTag)
        objtype = itypeGetTypeDcl(((RefNode *)objtype)->vtexp);
    return isMethodType(objtype) ? objtype : NULL;
}

// Can a range index this receiver? A one-dimensional array, a slice, or a
// reference to either -- which is what a borrow of one makes the receiver.
static int fnCallRangeReceiver(INode *objtype) {
    if (objtype->tag == RefTag)
        objtype = itypeGetTypeDcl(((RefNode *)objtype)->vtexp);
    if (objtype->tag == ArrayTag)
        return ((ArrayNode *)objtype)->dimens->used == 1;
    return objtype->tag == ArrayRefTag || objtype->tag == ArrayDerefTag;
}

// A place -- a field, an array element, a tuple element -- whose type is a
// '&uni' reference is seen -- read, lent or written -- only where every
// reference on the way to it is 'uni' too, or what holds it is held by value
// (mem-permissions.html#view, "Viewpoint Adaptation"): through a '&' or a '&mut' there may
// be another name for the same holder, and the one reference that promised to
// be unique would be reached by both. The access 'access', of type 'placetype'
// and naming the field 'fldname' (NULL for an element), is refused otherwise.
// The uses already reported for code they instantiated, few at a time.
static INode **fnCallUniUses = NULL;
static uint32_t fnCallUniUseCnt = 0;
static uint32_t fnCallUniUseCap = 0;

static void fnCallUniSeen(FnCallNode *access, INode *placetype, Name *fldname, INode *inst) {
    INode *uniref = itypeGetTypeDcl(placetype);
    if ((uniref->tag != RefTag && uniref->tag != ArrayRefTag && uniref->tag != VirtRefTag)
        || itypeGetTypeDcl(((RefNode*)uniref)->region) != (INode*)borrowRef
        || itypeGetTypeDcl(((RefNode*)uniref)->perm) != (INode*)uniPerm)
        return;
    INode *link = iexpPathNonUniLink((INode*)access);
    if (link == NULL)
        return;
    Name *permname = inodeGetName(itypeGetTypeDcl(((RefNode*)link)->perm));
    char *perm = permname ? &permname->namestr : "";
    char how[64];
    if (itypeGetTypeDcl(((RefNode*)link)->region) == (INode*)borrowRef || link->tag != RefTag)
        snprintf(how, sizeof(how), "a `&%s` reference", strcmp(perm, "ro") == 0 ? "" : perm);
    else
        snprintf(how, sizeof(how), "an owner with permission `%s`", perm);
    // Seen in code a generic use instantiated, the fault is the use's: it gave a
    // '&uni' to code that reaches it through a shared path. One error at the
    // outermost use, the author's own line, and none inside the library
    // (however many of its methods reach the element, and however deep).
    if (inst) {
        INode *use = inst;
        while (use->instnode)
            use = use->instnode;
        for (uint32_t i = 0; i < fnCallUniUseCnt; ++i)
            if (fnCallUniUses[i] == use)
                return;
        if (fnCallUniUseCnt == fnCallUniUseCap) {
            uint32_t cap = fnCallUniUseCap ? fnCallUniUseCap << 1 : 8;
            INode **grown = memAllocBlk(cap * sizeof(INode*));
            if (fnCallUniUseCnt)
                memcpy(grown, fnCallUniUses, fnCallUniUseCnt * sizeof(INode*));
            fnCallUniUses = grown;
            fnCallUniUseCap = cap;
        }
        fnCallUniUses[fnCallUniUseCnt++] = use;
        errorMsgNode(use, ErrorUniShared,
            "A `&uni` cannot be the type argument of this use: the generic code it instantiates reaches it, as %s, "
            "through %s, which could be another name for what holds it, and that would share what is supposed to be "
            "a unique reference.",
            fldname ? "a field" : "an element", how);
        return;
    }
    char what[128];
    if (fldname)
        snprintf(what, sizeof(what), "field `%s`", &fldname->namestr);
    else
        snprintf(what, sizeof(what), "element");
    errorMsgNode((INode*)access, ErrorUniShared,
        "The `&uni` %s cannot be seen through %s: that reference could be another name for what holds the %s, "
        "and reaching it would share what is supposed to be a unique reference. Reach it through a `&uni` reference or "
        "from what holds it by value.",
        what, how, fldname ? "field" : "element");
}

// We have an object that is an array, arrayref, ptr, or reference to an array
// We won't arrive here if a method or field was specified
// We can indexing into array or borrow reference to the indexed element
void fnCallArrIndex(FnCallNode *node) {
    if (!(node->flags & FlagIndex)) {
        errorMsgNode((INode *)node, ErrorBadIndex, "Indexing not supported on a value of this type.");
        return;
    }

    // A range, 'x[a..<b]', is a slice of part of the array only when borrowed.
    // Unborrowed it would copy or fill a segment (lib-collections.html, "Copy or
    // Fill Elements"), which is not implemented.
    if ((node->flags & FlagRange) && !(node->flags & FlagBorrow)) {
        errorMsgNode((INode *)node, ErrorBadIndex,
            "A range makes a slice when borrowed, as &x[a..<b]; copying or filling a segment of an array is not implemented");
        node->vtype = errorType;
        return;
    }

    // Correct number of indices? A range has its start and, unless it runs to
    // the end, its end
    INode *objtype = iexpGetTypeDcl(node->objfn);
    uint32_t nexpected = objtype->tag == ArrayTag ? ((ArrayNode*)objtype)->dimens->used : 1;
    uint32_t nargs = node->args? node->args->used : 0;
    if (node->flags & FlagRange)
        nexpected = nargs;
    if (nargs != nexpected) {
        errorMsgNode((INode *)node, ErrorBadIndex, "Incorrect number of indexing arguments");
        return;
    }
    // Ensure all indices are integers
    INode **indexp;
    uint32_t cnt;
    for (nodesFor(node->args, cnt, indexp)) {
        INode *indextype = iexpGetTypeDcl(*indexp);
        if (objtype->tag == PtrTag) {
            // Pointer supports signed or unsigned integer index
            int match = NoMatch;
            if (indextype->tag == UintNbrTag)
                match = iexpCoerce(indexp, (INode*)usizeType);
            else if (indextype->tag == IntNbrTag)
                match = iexpCoerce(indexp, (INode*)isizeType);
            if (!match)
                errorMsgNode((INode *)node, ErrorBadIndex, "Pointer index must be an integer");
        }
        else {
            // All other array types only support unsigned (positive) integer indexing
            int match = NoMatch;
            if (indextype->tag == UintNbrTag || (*indexp)->tag == ULitTag)
                match = iexpCoerce(indexp, (INode*)usizeType);
            if (!match)
                errorMsgNode((INode *)node, ErrorBadIndex, "Array index must be an unsigned integer");
        }
    }

    // Capture the element type returned
    switch (objtype->tag) {
    case ArrayTag:
        node->vtype = arrayElemType(objtype);
        break;
    case VectorTag:
        if (!vectorIndex(node))
            return;
        break;
    case RefTag: {
        // Resolve the pointee, exactly as fnCallTypeCheck did when it decided
        // this call was an index at all. Reading the tag off the unresolved
        // node instead made '&Alias' -- a reference to an alias of an array --
        // match neither arm, so a valid index was left with no element type and
        // reported as a return-type mismatch two lines later.
        INode *vtype = itypeGetTypeDcl(((RefNode *)objtype)->vtexp);
        if (vtype->tag == ArrayTag)
            node->vtype = arrayElemType(vtype);
        else if (vtype->tag == VectorTag) {
            if (!vectorIndex(node))
                return;
        }
        else if (vtype->tag == ArrayDerefTag)
            node->vtype = ((RefNode*)vtype)->vtexp;
        else {
            // fnCallTypeCheck resolved the same pointee to decide this call was
            // an index, and reaches here only for an array or a slice
            errorUnreachable((INode*)node, "an index through a reference to something that is not an array or slice");
            return;
        }
        break;
    }
    case ArrayRefTag:
        node->vtype = ((RefNode*)objtype)->vtexp;
        break;
    case PtrTag: {
        node->vtype = ((StarNode*)objtype)->vtexp;
        // Indexing a pointer steps by the element's size, which even '&p[1]'
        // computes
        INode *unsizedenum = itypeHeldUnsizedEnum(node->vtype);
        if (unsizedenum)
            itypeUnsizedEnumMsg((INode*)node, unsizedenum, "reached by indexing a pointer");
        break;
    }
    default:
        // fnCallTypeCheck calls this from its array, slice, reference and
        // pointer arms only, switching on this same receiver type
        errorUnreachable((INode*)node, "an index on a receiver type fnCallTypeCheck does not index");
        return;
    }

    // A '&uni' element is seen only through uni references, as a '&uni' field is
    // (the place's tag is what iexpPathNonUniLink walks from). A range's
    // elements are lent as a slice of them, not read: its type is no element's.
    node->tag = ArrIndexTag;
    if (!(node->flags & FlagRange))
        fnCallUniSeen(node, node->vtype, NULL, node->instnode);

    // If we are borrowing a reference to indexed element, fix up type. A range's
    // borrow is a slice of the elements it spans, with the same permission and
    // lifetime an element's borrow would have.
    if (node->flags & FlagBorrow) {
        assert(objtype->tag == RefTag || objtype->tag == ArrayRefTag);
        uint16_t reftag = (node->flags & FlagRange) ? ArrayRefTag : RefTag;
        RefNode *refnode = newRefNodeFull(reftag, (INode*)node, borrowRef, ((RefNode*)objtype)->perm, node->vtype);
        // An element of what a borrow points at lives exactly as long as the borrow
        // does, so it inherits its lifetime. borrowTypeCheck sets the scope on the
        // receiver it built; newRefNode defaults to 0, which means global, so
        // leaving it would let '&mut a[1]' on a local be returned from a function
        // while '&mut (p.x)' on the same local is refused.
        refnode->scope = ((RefNode*)objtype)->scope;
        node->vtype = (INode*)refnode;
    }
    node->tag = ArrIndexTag;
}

// Is this the type of a borrowed reference, whose scope is a lifetime?
static int fnCallIsBorrowType(INode *type) {
    return iexpIsBorrowType(type);
}

// The indexes in set position: those of the place being written to, while it is
// checked. A chain of field reads and indexes, 'a[g].b[i].n', marks every index
// in it, whatever its depth.
static FnCallNode **fnCallSetIndexes = NULL;
static uint32_t fnCallSetIndexUsed = 0;
static uint32_t fnCallSetIndexCap = 0;

static int fnCallIsSetIndex(FnCallNode *node) {
    for (uint32_t i = fnCallSetIndexUsed; i-- > 0; ) {
        if (fnCallSetIndexes[i] == node)
            return 1;
    }
    return 0;
}

static int fnCallIsPlainIndex(INode *link) {
    return link->tag == FnCallTag && (link->flags & FlagIndex) && ((FnCallNode*)link)->methfld == NULL
        && !(link->flags & (FlagBorrow | FlagRange));
}

uint32_t fnCallSetPlace(INode *place) {
    uint32_t mark = fnCallSetIndexUsed;
    while (place->tag == FnCallTag) {
        FnCallNode *call = (FnCallNode*)place;
        if (fnCallIsPlainIndex(place)) {
            if (fnCallSetIndexUsed == fnCallSetIndexCap) {
                fnCallSetIndexCap = fnCallSetIndexCap ? fnCallSetIndexCap * 2 : 16;
                fnCallSetIndexes = (FnCallNode**)realloc(fnCallSetIndexes, fnCallSetIndexCap * sizeof(FnCallNode*));
            }
            fnCallSetIndexes[fnCallSetIndexUsed++] = call;
        }
        // Only an index, 'x[i]', or a field read, 'x.f', leads on to the place's root
        else if ((call->flags & FlagIndex) || call->methfld == NULL || !isNameUseNode(call->methfld)
            || call->args != NULL || (call->flags & FlagOperator))
            break;
        place = call->objfn;
    }
    return mark;
}

void fnCallSetPlaceEnd(uint32_t mark) {
    fnCallSetIndexUsed = mark;
}

FnCallNode *fnCallSetIndexRoot(INode *lval) {
    return fnCallIsPlainIndex(lval) ? (FnCallNode*)lval : NULL;
}

// The narrowest lifetime among the borrowed-reference arguments whose borrows
// a value of the type 'wanted', the result, may hold, as the highest scope
// number: 0 when there is none. What a call may store through a writable
// argument is the loan walk's (pwCallStores).
// Every borrowed reference in a signature written without a lifetime shares
// one, and every one written with a name shares it with the others written
// with that name, and with those its 'where' clause orders shorter, and with
// nothing else (doc/manual/mem-lifetimes.html): so 'wanted' may hold the borrows
// of an argument whose parameter's own lifetime flows to it (lifeCarry), or,
// where only what that points at holds one that does, the borrows held there,
// and the only lifetime those have in common is the shortest. What a borrowed
// struct holds has no scope here: the loan walk follows it.
static uint16_t fnCallNarrowestBorrowScope(FnCallNode *node, FnSigNode *fnsig, INode *wanted) {
    if (fnsig && !fnsig->lifenamed)
        fnsig = NULL;
    uint16_t narrowest = 0;
    INode **argsp;
    uint32_t cnt;
    uint32_t i = 0;
    for (nodesFor(node->args, cnt, argsp)) {
        INode *argtype = iexpGetTypeDcl(*argsp);
        uint32_t at = i++;
        if (!fnCallIsBorrowType(argtype))
            continue;
        uint32_t slots;
        int carry = fnsig == NULL || at >= fnsig->parms->used ? LifeCarryWhole
            : lifeCarry(fnsig, ((IExpNode*)nodesGet(fnsig->parms, at))->vtype, wanted, &slots);
        uint16_t scope = 0;
        if (carry == LifeCarryWhole)
            scope = ((RefNode*)argtype)->scope;
        else if (carry == LifeCarryHeld) {
            INode *held = itypeGetTypeDcl(((RefNode*)argtype)->vtexp);
            if (fnCallIsBorrowType(held))
                scope = ((RefNode*)held)->scope;
        }
        if (scope > narrowest)
            narrowest = scope;
    }
    return narrowest;
}

// A parameter whose reference is written ''static' takes only a global borrow.
// A variable holding a borrow its type does not record is the loan walk's to
// check (pwCall).
static void fnCallStaticArgs(FnCallNode *node, FnSigNode *fnsig) {
    INode **argsp;
    uint32_t cnt;
    uint32_t i = 0;
    for (nodesFor(node->args, cnt, argsp)) {
        if (i >= fnsig->parms->used)
            break;
        INode *argtype = iexpGetTypeDcl(*argsp);
        INode *parmtype = ((IExpNode*)nodesGet(fnsig->parms, i))->vtype;
        ++i;
        if (!fnCallIsBorrowType(argtype) || ((RefNode*)argtype)->scope == 0)
            continue;
        char *lives = ((RefNode*)argtype)->scope == 1 ? "a borrow this function's caller lent" : "a value of this function";
        if (lifeIsStatic(parmtype))
            errorMsgNode(*argsp, ErrorCallEscape,
                "This parameter's lifetime is ''static', so the borrow handed to it must be global: this one lives only as long as %s.",
                lives);
        // A type parameter's ''static' bound makes the parameter's own
        // reference global in the instance (lifetime.h, "Lifetime bounds")
        else if (fnsig->lifestatic && lifeIsOwnBorrow(parmtype) && lifePartStatic(fnsig, parmtype, LifePartOwn)) {
            Name *tparm = lifeStaticBoundOf(fnsig, parmtype);
            errorMsgNode(*argsp, ErrorLifetimeBound,
                "The type parameter %s is bounded by ''static' ('%s + 'static'), so the borrow handed in for it must be global: this one lives only as long as %s.",
                tparm ? &tparm->namestr : "here", tparm ? &tparm->namestr : "T", lives);
        }
    }
}

// A copy of a returned borrowed reference's type belonging to this call site,
// carrying the lifetime this call gives it. The declared return type is one
// node shared by every call, so the scope cannot be written there.
static INode *fnCallScopedBorrow(FnCallNode *node, INode *rettype, uint16_t scope) {
    RefNode *retref = (RefNode*)rettype;
    RefNode *callref = newRefNodeFull(rettype->tag, (INode*)node, borrowRef, retref->perm, retref->vtexp);
    callref->scope = scope;
    return (INode*)callref;
}

// Several returned values need the same per-call-site treatment element by
// element, because a multi-value assignment checks each returned borrow against
// the lifetime of its own lval. Elements that are not borrows are shared with
// the declaration's tuple, which nothing writes a scope onto.
static void fnCallScopeRetTuple(FnCallNode *node, TupleNode *rettuple, uint16_t scope) {
    INode **elemp;
    uint32_t cnt;
    int anyborrow = 0;
    for (nodesFor(rettuple->elems, cnt, elemp))
        anyborrow |= fnCallIsBorrowType(itypeGetTypeDcl(*elemp));
    if (!anyborrow)
        return;
    TupleNode *calltuple = newTupleNode(rettuple->elems->used);
    calltuple->tag = TTupleTag;
    copyNodeLex((INode*)calltuple, (INode*)node);
    for (nodesFor(rettuple->elems, cnt, elemp)) {
        INode *elemtype = itypeGetTypeDcl(*elemp);
        nodesAdd(&calltuple->elems, fnCallIsBorrowType(elemtype)
            ? fnCallScopedBorrow(node, elemtype, scope) : *elemp);
    }
    node->vtype = (INode*)calltuple;
}

// Does this type-checked expression call a function declared to return 'Never'?
// Such a call does not return, so it may end a block as a 'return' does.
int fnCallIsNever(INode *node) {
    return node->tag == FnCallTag && itypeIsNever(((FnCallNode *)node)->vtype);
}

// A virtual dispatch's receiver that is an owning virtual reference ('Uni[Trait]',
// Trait an open trait) is lent to the method as a borrowed one, with the permission the
// method declares for 'self', as a plain owner is lent to a 'self: &' or 'self
// &mut' method: a recast that flow analysis reads as a borrow of what the owner
// points at (pwOwnedLent), so the owner stays, frozen while the call uses it.
// Passed as it is, the owner was moved into the call. A 'self: &uni' method
// is lent by a borrow of what the owner points at (borrowOwnerLend), for a recast
// to a move type would move the owner. A '&<uni' receiver held in a place is
// reborrowed (borrowUniReborrow), and so is not used up by its first call.
static void fnCallLendVirtOwner(INode **selfp, INode *parmtype) {
    RefNode *owner = (RefNode*)iexpGetTypeDcl(*selfp);
    RefNode *parm = (RefNode*)itypeGetTypeDcl(parmtype);
    if (owner->tag != VirtRefTag || parm->tag != RefTag)
        return;
    RefNode *lent = newRefNodeFull(VirtRefTag, *selfp, borrowRef, parm->perm, owner->vtexp);
    // The owner's markers are the lent borrow's: a call through an owner marked
    // '+ ShapeKeeping' keeps the caller's borrows
    lent->marks = owner->marks;
    // A '&<uni' held in a place is reborrowed, not used up, by a call through
    // it, as a '&uni' is by one of its methods: the method gets a borrow of the
    // place, with the permission 'self' declares
    if (itypeGetTypeDcl(owner->region) == borrowRef) {
        if (borrowUniReborrows(*selfp, (INode*)lent))
            borrowUniReborrow(selfp, (INode*)lent);
        return;
    }
    // A 'self: &uni' method is lent the owner as a '&<uni', a move type that
    // would move it: lend it by a borrow of what it owns, so that it stays
    if (itypeIsMove((INode*)lent)) {
        if (iexpIsLval(*selfp))
            borrowOwnerLend(selfp, (INode*)lent);
        return;
    }
    iexpCoerce(selfp, (INode*)lent);
}

// At this point, we have a properly-lowered function call. objfn could be:
// - nameuse to a function dcl
// - an indirect ref/ptr to a function
// - a de-reffed ref/ptr to a function
// From the function's signature, we want to pick up the return type
// and ensure that all arguments are specified and coerced to the right types
static INode *fnCallBrandPathTake(FnCallNode *call);

void fnCallFinalizeArgs(TypeCheckState *pstate, FnCallNode *node) {
    FnSigNode *fnsig = (FnSigNode*)iexpGetDerefTypeDcl(node->objfn);
    assert(fnsig->tag == FnSigTag);

    // An init fills memory that holds no value yet, which only a construction
    // has: called on a value, it would write over one without finalizing it
    INode *initdcl = isNameUseNode(node->objfn) ? ((NameUseNode*)node->objfn)->dclnode : NULL;
    if (initdcl && initdcl->tag == FnDclTag && fnDclIsInit((FnDclNode*)initdcl)) {
        INode *owner = inodeGetOwner(initdcl);
        errorMsgNode((INode*)node, ErrorInitCall,
            "An init runs only in a construction, which gives it memory to fill: '%s(...)'.",
            owner && owner->tag == StructTag ? &((StructNode*)owner)->namesym->namestr : "T");
    }

    // A raw move of a value holding a traced reference hides it from a collector
    // unless its method's type says how to reach it (judged once every type is laid out)
    if (initdcl && initdcl->tag == FnDclTag && (((FnDclNode*)initdcl)->dclinfo.facts & DclIntrinsic)
        && intrinsicIsDeclared((FnDclNode*)initdcl))
        regionTracedRawCall(pstate, node, (FnDclNode*)initdcl);

    // A GPU has no operating system and no C library: a function defined
    // elsewhere is a call to code that is not there. The exceptions are the C
    // library's math, which a GPU lowers to its own instructions, and core's
    // own, whose 'panic' a GPU records (genlGpuPanic). A C binding's own
    // inline functions call what they wrap, and are refused where a kernel
    // calls them, at generation (genlFnCallInternal)
    if (flowGpuRefuses((INode*)node) && initdcl && initdcl->tag == FnDclTag
        && flowGpuExternRefused((FnDclNode*)initdcl, fnsig->parms->used)) {
        ModuleNode *callermod = pstate->fn ? dclInfoGetModule((INode*)pstate->fn) : NULL;
        if (callermod == NULL || !(callermod->dclinfo.facts & DclCName))
            errorMsgNode((INode*)node, ErrorGpuUnavailable, flowGpuExternMsg,
                &((FnDclNode*)initdcl)->namesym->namestr);
    }

    // Establish the return type of the function call (or error if not what was expected)
    if (node->vtype != unknownType && !itypeIsSame(fnsig->rettype, node->vtype)) {
        errorMsgNode((INode*)node, ErrorNoMeth, "Type of call's returned value does not match what is expected");
    }
    node->vtype = fnsig->rettype;

    // Ensure we have enough arguments, based on how many expected
    int argsunder = fnsig->parms->used - node->args->used;
    if (argsunder < 0) {
        errorMsgNode((INode*)node, ErrorManyArgs, "Too many arguments specified vs. function declaration");
        return;
    }

    // Coerce provided arguments to expected types. Where the signature names
    // an invariant lifetime, the arguments bind each to the brand they carry,
    // one brand per name: an arena and a key of another arena's are refused
    // here (lifeBrandsCoerce).
    LifeBind *brands = lifeSigHasBrands(fnsig) ? lifeBindBegin(fnsig) : NULL;
    INode *brandpath = lifeInvariantSeen ? fnCallBrandPathTake(node) : NULL;
    if (brands && brandpath)
        lifeBindUse(brands, itypeGetTypeDcl(brandpath), brandpath, (INode*)node);
    // A generic function's instance names its arguments' brands by place: the
    // type arguments it was called with give them, 'mem.readRaw[T](p)'
    if (brands && isNameUseNode(node->objfn) && ((NameUseNode*)node->objfn)->lifeuse
        && ((NameUseNode*)node->objfn)->lifeuse->typeargs && ((NameUseNode*)node->objfn)->dclnode)
        lifeBindArgs(brands, itypeInstanceTypeArgs(((NameUseNode*)node->objfn)->dclnode),
            ((NameUseNode*)node->objfn)->lifeuse->typeargs, (INode*)node);
    INode **argsp;
    uint32_t cnt;
    INode **parmp = &nodesGet(fnsig->parms, 0);
    for (nodesFor(node->args, cnt, argsp)) {
        if (cnt == node->args->used && (node->flags & FlagVDisp))
            fnCallLendVirtOwner(argsp, ((IExpNode*)*parmp)->vtype);
        // Make sure the type matches (and coerce as needed)
        // (but not for vref as self)
        // (A string literal wanted as a read-only borrow of a type declaring
        // 'fromLiteral' is lent as a temporary of it: iexpCoerceIn.)
        // (A value wanted as a read-only borrow of its type is lent: borrowLendArg.)
        if (!borrowLendArg(pstate, argsp, ((IExpNode*)*parmp)->vtype)
            && !(cnt == node->args->used && (node->flags & FlagVDisp))) {
            // A lock-managed reference lends nothing but through a borrow
            INode *argtype = iexpGetTypeDcl(*argsp);
            INode *parmtype = iexpGetTypeDcl(*parmp);
            if (argtype->tag == RefTag && permIsLock(((RefNode*)argtype)->perm)
                && parmtype->tag == RefTag && ((RefNode*)parmtype)->region == borrowRef)
                permLockRefused(*argsp, ((RefNode*)argtype)->perm, "lend the value");
            else {
                int whycode;
                char *why = fnSigCallRefusal(argtype, parmtype, &whycode);
                char privwhy[400];
                if (why)
                    fnSigRefusalMsg(*argsp, whycode, why);
                else if (structPrivateRefWhy(privwhy, sizeof(privwhy), argtype, parmtype))
                    errorMsgNode(*argsp, ErrorPrivateMatch, "Expression's type does not match declared parameter.%s", privwhy);
                else if (structDefaultRefWhy(privwhy, sizeof(privwhy), argtype, parmtype))
                    errorMsgNode(*argsp, ErrorInvType, "Expression's type does not match declared parameter.%s", privwhy);
                else {
                    char types[460];
                    errorMsgNode(*argsp, ErrorInvType, "Expression's type does not match declared parameter%s%s",
                        iexpImmBorrowHint(*argsp, ((IExpNode*)*parmp)->vtype),
                        iexpSizeTypes(types, sizeof(types), *argsp, ((IExpNode*)*parmp)->vtype));
                }
            }
        }
        parmp++;
    }
    if (brands) {
        lifeBindEnd(brands);
        lifeBindClose(brands, (INode*)node);
    }

    // If we have too few arguments, use default values, if provided
    if (argsunder > 0) {
        if (((VarDclNode*)*parmp)->value == NULL)
            errorMsgNode((INode*)node, ErrorFewArgs, "Function call requires more arguments than specified");
        else {
            while (argsunder--) {
                // One default value node serves every call that takes it,
                // except 'srcFile()' and 'srcLine()', which answer where the
                // call taking them is: each such call gets a copy of its own,
                // placed there
                INode *dflt = ((VarDclNode*)*parmp)->value;
                if (intrinsicIsSrcDefault(dflt))
                    dflt = intrinsicSrcCallAt(dflt, (INode*)node);
                // A string literal for a type declaring 'fromLiteral' is made
                // here, a copy of it coerced as a literal written as this
                // call's argument is: the temporary of its own, dropped with
                // this call's statement (or the value, by value)
                else if (slitDefaultDeferred(dflt, ((IExpNode*)*parmp)->vtype)) {
                    dflt = cloneSLitNode((SLitNode*)dflt);
                    if (!iexpCoerceIn(pstate, &dflt, ((IExpNode*)*parmp)->vtype))
                        errorMsgNode((INode*)node, ErrorInvType,
                            "This parameter's default is a string literal, made into the wanted type where the call is, which needs a function's body: a global's initializer or a constant has no statement for the temporary.");
                }
                nodesAdd(&node->args, dflt);
                parmp++;
            }
        }
    }

    // An atomic intrinsic's orderings are read where it is called, so are
    // checked there, lowered or not
    INode *callee = isNameUseNode(node->objfn) ? ((NameUseNode*)node->objfn)->dclnode : node->objfn;
    if (callee && callee->tag == FnDclTag && (((FnDclNode*)callee)->dclinfo.facts & DclIntrinsic)) {
        intrinsicCallCheck(node, (FnDclNode*)callee);
        intrinsicTargetCheck(pstate->fn, node, (FnDclNode*)callee);
    }

    // A returned borrowed reference lives as long as the narrowest borrow the
    // call was handed. The declared return type is one node shared by every
    // call site, so the scope goes on a type node of the call's own, exactly as
    // fnCallArrIndex builds one for an element borrow; the lifetime checks in
    // assignlvalrtype and returnFlowEscape then read it from there. A call
    // returning several values gets a tuple of its own on the same terms.
    // With no borrowed argument the declaration's own global scope stands, and
    // so it does for a result whose lifetime no parameter shares: ''static',
    // or a name no parameter is given.
    if (fnsig->lifenamed)
        fnCallStaticArgs(node, fnsig);
    uint16_t narrowest = fnCallNarrowestBorrowScope(node, fnsig, fnsig->rettype);
    INode *rettype = itypeGetTypeDcl(fnsig->rettype);
    if (narrowest != 0) {
        if (fnCallIsBorrowType(rettype))
            node->vtype = fnCallScopedBorrow(node, rettype, narrowest);
        else if (rettype->tag == TTupleTag)
            fnCallScopeRetTuple(node, (TupleNode*)rettype, narrowest);
    }

    // The result's invariant lifetimes are the brands the arguments bound, and
    // one no parameter names is minted here, fresh for this call site
    if (brands) {
        node->vtype = lifeBrandSubst(node->vtype, brands, (INode*)node);
        lifeKeyBorrow(node->vtype, (INode*)node);
    }
}

// objfn is a function or a pointer to one. Make sure it is called correctly.
void fnCallFnSigTypeCheck(TypeCheckState *pstate, FnCallNode *node) {
    if ((node->flags & FlagIndex) || node->methfld != NULL) {
        errorMsgNode((INode*)node->objfn, ErrorNoMeth, "A function may not be called using indexing or a method.");
        return;
    }
    fnCallFinalizeArgs(pstate, node);
}

Name *fnCallOpEqMethod(Name *opeqname) {
    if (opeqname == plusEqName) return plusName;
    if (opeqname == minusEqName) return minusName;
    if (opeqname == multEqName) return multName;
    if (opeqname == divEqName) return divName;
    if (opeqname == remEqName) return remName;
    if (opeqname == orEqName) return orName;
    if (opeqname == andEqName) return andName;
    if (opeqname == xorEqName) return xorName;
    if (opeqname == shlEqName) return shlName;
    if (opeqname == shrEqName) return shrName;
    return NULL;
}

// Lower integer field index for tuple
int fnCallLowerIntField(FnCallNode *callnode) {
    if (callnode->methfld == NULL || callnode->methfld->tag != ULitTag || callnode->args != NULL)
        return 0;
    // Resolved, since the object's type may be a name standing for the tuple
    TupleNode* ttuple = (TupleNode*)iexpGetTypeDcl(callnode->objfn);
    uint64_t index = ((ULitNode*)callnode->methfld)->uintlit;
    if (index >= (uint64_t)ttuple->elems->used)
        return 0;
    callnode->vtype = nodesGet(ttuple->elems, index);
    callnode->tag = FldAccessTag;
    fnCallUniSeen(callnode, callnode->vtype, NULL, callnode->instnode);
    return 1;
}

// A number after '.' is not a name, so it must not reach the method and field
// lookups, which take one. A reference or pointer to a tuple reaches the element
// through what it points at, as a field is reached through a reference to a
// struct; a receiver whose dispatch would look the number up as a name is told
// it has no numbered elements. Answer 0 to leave the node to the dispatch: a
// member that is a name, a tuple itself, or a receiver the dispatch refuses
// on its own.
static int fnCallLowerRefIntField(FnCallNode *callnode, INode *objtype) {
    if (callnode->methfld == NULL || callnode->methfld->tag != ULitTag)
        return 0;
    switch (objtype->tag) {
    case RefTag:
    case PtrTag: {
        INode *held = itypeGetTypeDcl(objtype->tag == RefTag
            ? ((RefNode*)objtype)->vtexp : ((StarNode*)objtype)->vtexp);
        if (held->tag != TTupleTag)
            break;
        derefInject(&callnode->objfn);
        if (fnCallLowerIntField(callnode) == 0)
            errorMsgNode((INode*)callnode, ErrorNoMeth, "Invalid expression on a tuple");
        return 1;
    }
    case StructTag:
    case IntNbrTag:
    case UintNbrTag:
    case FloatNbrTag:
    case ArrayRefTag:
    case VirtRefTag:
        break;
    default:
        return 0;
    }
    errorMsgNode((INode*)callnode, ErrorNoMbr,
        "A number after '.' names a tuple's element, and this is not a tuple or a reference to one.");
    callnode->vtype = errorType;
    return 1;
}

// Refuse a pointer's '+', '-', '+=', '-=', '++' and '--', and the difference of
// two pointers, where it points at an '@unsized' enum: each steps by, or counts
// in, the element's size, and such an enum has no single one
static void fnCallRefusePtrStep(INode *callnode, FnDclNode *selected, INode *selftype) {
    if (selected->value == NULL || selected->value->tag != IntrinsicTag)
        return;
    switch (((IntrinsicNode*)selected->value)->intrinsicFn) {
    case AddIntrinsic:
    case SubIntrinsic:
    case DiffIntrinsic:
    case AddEqIntrinsic:
    case SubEqIntrinsic:
    case IncrIntrinsic:
    case DecrIntrinsic:
    case IncrPostIntrinsic:
    case DecrPostIntrinsic:
        break;
    default:
        return;
    }
    // A method that changes the pointer holds it by reference
    if (selftype->tag == RefTag)
        selftype = itypeGetTypeDcl(((RefNode*)selftype)->vtexp);
    if (selftype->tag != PtrTag)
        return;
    INode *unsizedenum = itypeHeldUnsizedEnum(((StarNode*)selftype)->vtexp);
    if (unsizedenum)
        itypeUnsizedEnumMsg(callnode, unsizedenum, "reached by pointer arithmetic");
}

// Report why the name the caller used selected no single candidate.
// 'kind' names what the name declares, for a call ("function") or a method call ("method").
// 'binding' names the candidates, for the parameter note (NULL: none); 'parmoff' is how many of
// a candidate's parameters the call's arguments do not spell (1 where 'self' is the receiver).
static void fnCallNoCandidate(INode *callnode, enum OverloadMatch status, Name *namesym, char *kind, INode *binding, uint32_t parmoff) {
    if (status == OverloadAmbiguous && iNsTypeAmbiguous[0] && iNsTypeAmbiguous[1])
        errorMsgNode(callnode, ErrorAmbigCandidate,
            "More than one %s declared by `%s` accepts these arguments (`%s` and `%s`). Call a concrete name or convert the arguments.",
            kind, &namesym->namestr, &iNsTypeAmbiguous[0]->namesym->namestr, &iNsTypeAmbiguous[1]->namesym->namestr);
    else if (status == OverloadAmbiguous)
        errorMsgNode(callnode, ErrorAmbigCandidate,
            "More than one %s declared by `%s` accepts these arguments. Call a concrete name or convert the arguments.",
            kind, &namesym->namestr);
    else {
        // An argument already reported as bad is no candidate's to take, and
        // the report that made it bad is the one
        FnCallNode *call = (FnCallNode*)callnode;
        INode **argp;
        uint32_t argcnt;
        if (call->args) {
            for (nodesFor(call->args, argcnt, argp)) {
                if (inodeIsError(*argp))
                    return;
            }
        }
        // A value refused for a '+ ShapeKeeping' reference is the reason, and is told as
        // a function taking the same value tells it
        if (status == OverloadNone && shapeRefusedReport(callnode))
            return;
        // Where a candidate declares a borrow '&T' and the call gave a value of T, the
        // parameter is why it refused; the rule stays, the note says what to write
        if (status == OverloadNone && binding && call->args) {
            uint32_t argi = 0;
            for (nodesFor(call->args, argcnt, argp)) {
                INode *parm;
                if (isExpNode(*argp)
                    && (parm = iNsTypeBorrowParm(binding, argi + parmoff, *argp))) {
                    errorMsgNode(callnode, ErrorNoCandidate,
                        "No %s declared by `%s` accepts the call's arguments. Parameter `%s` takes a borrow, and the argument is a value: pass a borrow, `&x`.",
                        kind, &namesym->namestr, &((VarDclNode*)parm)->namesym->namestr);
                    return;
                }
                ++argi;
            }
        }
        errorMsgNode(callnode, ErrorNoCandidate,
            "No %s declared by `%s` accepts the call's arguments.", kind, &namesym->namestr);
    }
}

// Answer whether every '[]' a type declares lends a borrow: returns a borrowed
// reference, as Rust's 'Index' does, so that 'x[i]' names a place the borrow
// reaches. A '[]' returning a value (String's byte) names no place.
static int fnCallIndexLends(INode *held) {
    while (held->tag == RefTag)
        held = itypeGetTypeDcl(((RefNode*)held)->vtexp);
    if (held->tag != StructTag)
        return 0;
    INode *index = aliasDclResolve(iNsTypeFindFnField((INsTypeNode*)held, indexName));
    INode **candp;
    uint32_t ncand;
    if (index == NULL)
        return 0;
    if (index->tag == FnDclTag) {
        candp = &index;
        ncand = 1;
    }
    else if (index->tag == FnOverloadDclTag) {
        Nodes *overloads = ((FnOverloadDclNode*)index)->overloads;
        candp = &nodesGet(overloads, 0);
        ncand = overloads->used;
    }
    else
        return 0;
    for (uint32_t i = 0; i < ncand; ++i) {
        INode *sig = ((FnDclNode*)candp[i])->vtype;
        if (sig == NULL || sig->tag != FnSigTag)
            return 0;
        INode *ret = ((FnSigNode*)sig)->rettype;
        // A generic '[]' (an arena's, '`[]`[T]') keeps its signature as written
        // until an instance is made: a written '&T' is still the borrow node
        if (((FnDclNode*)candp[i])->genericinfo && ret->tag == BorrowTag)
            continue;
        ret = itypeGetTypeDcl(ret);
        if ((ret->tag != RefTag && ret->tag != ArrayRefTag && ret->tag != VirtRefTag)
            || itypeGetTypeDcl(((RefNode*)ret)->region) != borrowRef)
            return 0;
    }
    return 1;
}

// Is this '&imm x[i]': an index of a borrow written '&imm' (borrowReassocIndex made the
// borrow of 'x' the receiver, as '(&imm x)[i]')?
static int fnCallImmIndex(FnCallNode *node) {
    return (node->flags & FlagIndex) && (node->flags & FlagBorrow) && node->objfn->tag == BorrowTag
        && ((RefNode*)node->objfn)->perm != unknownType && isTypeNode(((RefNode*)node->objfn)->perm)
        && itypeGetTypeDcl(((RefNode*)node->objfn)->perm) == (INode*)immPerm;
}

// The method an index or a call that names none calls: '()' for a call; for an
// index '[]', or '&[]' where the element is wanted as a place that may be
// written. '&x[i]' with no permission written is the read-only borrow of the
// place '[]' lends ('Index'), as '&*x.`[]`(i)'; '&mut x[i]', '&uni x[i]',
// '&imm x[i]' and an index in set position ('x[i] = v', fnCallIsSetIndex)
// borrow through '&[]' ('IndexMut'). Where the type's '[]' gives a value, it
// names no place, and '&x[i]' keeps '&[]', which such a type refuses as before.
static Name *fnCallImplicitName(FnCallNode *node, INode *objtype) {
    if (!(node->flags & FlagIndex))
        return parensName;
    if (!(node->flags & FlagBorrow))
        return indexName;
    // '&imm x[i]' calls '[]' too, where every '[]' lends (fnCallIndexLends); the borrow of
    // 'x' is its receiver, which must be 'imm' (fnCallImmIndex)
    if (fnCallImmIndex(node) && fnCallIndexLends(objtype))
        return indexName;
    if (node->objfn->tag == BorrowTag && ((RefNode*)node->objfn)->perm == unknownType
        && fnCallIndexLends(objtype))
        return indexName;
    // '&a[i][j]': the receiver is the inner link of the same borrow, '(&a)[i]',
    // already lowered; where it lent read-only through '[]', so does this link
    INode *inner = node->objfn;
    if (inner->tag == FnCallTag && (inner->flags & FlagIndex) && (inner->flags & FlagBorrow)) {
        INode *innertype = iexpGetTypeDcl(inner);
        if (innertype->tag == RefTag && !(permGetFlags(((RefNode*)innertype)->perm) & MayWrite)
            && fnCallIndexLends(objtype))
            return indexName;
    }
    return refIndexName;
}

// '&x[i]' hands the type's '&[]' a read-only borrow of 'x' as its receiver,
// which a '&[]' declaring 'self: &mut' refuses. That refusal is the rule; what
// this adds is the reason and the spellings that work, reported in place of the
// bare no-candidate message where a '&mut' receiver would have been accepted.
// A plain '&x[i]' reaches '&[]' only where the type's '[]' gives a value, not
// a place (fnCallImplicitName), and '&imm x[i]' always does.
// The probe alters nothing. Answer whether it reported.
static int fnCallRefIndexWantsMut(FnCallNode *callnode, INode *foundnode, Name *methsym, enum OverloadMatch status) {
    if (status != OverloadNone || methsym != refIndexName || !(callnode->flags & FlagIndex))
        return 0;
    INode *recvtype = iexpGetTypeDcl(callnode->objfn);
    if (recvtype->tag != RefTag || (permGetFlags(((RefNode*)recvtype)->perm) & MayWrite))
        return 0;
    INode *mutrecvr = newBorrowMutRef(callnode->objfn, ((RefNode*)recvtype)->vtexp, newPermUseNode(mutPerm));
    enum OverloadMatch mutstatus;
    if (iNsTypeFindMethod(foundnode, &mutrecvr, callnode->args, &mutstatus) == NULL)
        return 0;
    errorMsgNode((INode*)callnode, ErrorNoCandidate,
        "`&x[i]` hands `&[]` a read-only receiver, and this type's `&[]` takes `self: &mut`. "
        "Write `x[i]` to read the element, or `&mut x[i]` to borrow it through a mutable receiver.");
    return 1;
}

// '(*p).push(x)' and 'p.push(x)' on a raw pointer are refused: the method's
// receiver is a borrow of '*p', a reference made from a pointer, and a pointer
// is never borrowed from until 'trust' exists (fnCallBorrowReceiver). That
// refusal is the rule; this adds the reason and the spellings that work, in
// place of the bare no-candidate message, where a borrow of '*p' would have
// been accepted. The probe alters nothing. Answer whether it reported.
static int fnCallPtrReceiverNotBorrowed(FnCallNode *callnode, INode *foundnode, Name *methsym, enum OverloadMatch status) {
    if (status != OverloadNone)
        return 0;
    INode *obj = callnode->objfn;
    INode *objtype = iexpGetTypeDcl(obj);
    INode *pointee;
    if (obj->tag == DerefTag && iexpGetTypeDcl(((StarNode*)obj)->vtexp)->tag == PtrTag)
        pointee = objtype;
    else if (objtype->tag == PtrTag)
        pointee = itypeGetTypeDcl(((StarNode*)objtype)->vtexp);
    else
        return 0;
    if (!isMethodType(pointee))
        return 0;
    PermNode *perms[2] = { roPerm, mutPerm };
    for (int i = 0; i < 2; ++i) {
        INode *probe = newBorrowMutRef(obj, pointee, newPermUseNode(perms[i]));
        enum OverloadMatch probestatus;
        if (iNsTypeFindMethod(foundnode, &probe, callnode->args, &probestatus) == NULL)
            continue;
        errorMsgNode((INode*)callnode, ErrorNoCandidate,
            "A pointer is never borrowed from until `trust` exists, and `%s` takes a borrow of what the pointer points at. "
            "Write `(&mut *p).%s(..)` for a method that writes, or `(&*p).%s(..)` for one that only reads.",
            &methsym->namestr, &methsym->namestr, &methsym->namestr);
        return 1;
    }
    return 0;
}

// An operator or an index wanting a number, given a bool, which never coerces to
// one: 'n + b', '1u8 == b' and 'list[b]' select nothing. That refusal is the
// rule; this reports it as the bool coercion it is, naming the conversion, in
// place of the bare no-candidate message, where a candidate declares a number
// in that argument's place. Answer whether it reported.
static int fnCallBoolOperandWantsNumber(FnCallNode *callnode, INode *foundnode, enum OverloadMatch status) {
    if (status != OverloadNone || !(callnode->flags & (FlagOperator | FlagIndex)) || callnode->args == NULL)
        return 0;
    INode **argsp;
    uint32_t cnt;
    uint32_t argi = 0;
    for (nodesFor(callnode->args, cnt, argsp)) {
        INode *wanted;
        if (isExpNode(*argsp) && iexpGetTypeDcl(*argsp) == (INode*)boolType
            && (wanted = iNsTypeNumberParm(foundnode, argi))) {
            errorMsgNode(*argsp, ErrorBoolNotNbr,
                "A bool is not a number, and %s is wanted here. Convert it explicitly, '%s.from(b)', which gives 0 or 1.",
                itypeName(wanted), itypeName(wanted));
            return 1;
        }
        // Nor does a char reach a number, a number a char, or a non-ASCII
        // character literal a u8; the same report names the conversion
        if (isExpNode(*argsp) && (wanted = iNsTypeNumberParm(foundnode, argi))
            && iexpCharNumberMismatch(*argsp, wanted))
            return 1;
        ++argi;
    }
    return 0;
}

static void fnCallUniFieldSeen(FnCallNode *access, FieldDclNode *fld, INode *lexnode) {
    fnCallUniSeen(access, fld->vtype, ((NameUseNode*)access->methfld)->namesym, lexnode->instnode);
}

// Find the one field or method that accepts the call's receiver and arguments,
// then lower the node to a function call (objfn+args) or field access (objfn+methfld).
// A receiver held through a reference or pointer is dereferenced where the selected
// method declared 'self' by value; a receiver held as a value is borrowed where it
// declared 'self: &' or 'self: &mut'; and an operator written on a pointer does not
// reach through at all.
// The access reaching field 'fld' on 'obj', positioned on 'lexnode'. For a
// declared field that is one field access; for a folded copy it is an access
// per hop, root first, and then one for the copy itself -- the nesting the
// hand-written path 'obj.hop.field' produces, so that borrowing, permissions
// and generation see the true target. The copy carries the index, type and
// permission of the field it stands for, so the access naming it is generated
// as an access to that field.
INode *fnCallFieldAccess(INode *obj, FieldDclNode *fld, INode *lexnode) {
    if (fld->hop)
        obj = fnCallFieldAccess(obj, fld->hop, lexnode);
    derefInject(&obj);  // reach through a reference or pointer, as any field access does
    FnCallNode *access = newFnCallLower(lexnode, obj, 0);
    access->methfld = newNameUseFromDclNode((INode*)fld, lexnode);
    access->vtype = lifeBrandField(((IExpNode*)obj)->vtype, fld->vtype, lexnode);
    access->tag = FldAccessTag;
    fnCallUniFieldSeen(access, fld, lexnode);
    return (INode*)access;
}

// Rule 1: reaching a name analyzes its declaration, and a member name reaches
// every candidate it declares. Selection compares each candidate's signature
// with the receiver and arguments, so the signature has to be type checked
// first. A method of the type whose own method is making the call may not be
// yet: the type checks its methods in order, so one declared later -- or spliced
// in after the type's own, as an enum's methods are into each variant -- is
// still waiting, and its unchecked signature accepted nothing. A bare call has
// always had this through its name use; 'self.name()' now has it too.
//
// An overload name's candidates are free functions of a module as often as
// members of a type, and one declared later in its module is as unchecked: its
// parameters may still be compared, but a return type such as 'List[Vec2]' is
// still the generic call it was written as.
//
// The walk state is the candidate's own type's (Rule 8): the caller may be a
// method of some other type, and fnDclTypeCheck compares a method's self with
// the type it is checked under. A module's function is checked with no type
// around it, as the module's own walk checks it. A candidate already analyzed,
// or under way and so with its signature checked, is left alone, and so is a
// method of a number type: corenumber builds those typed, with intrinsic
// bodies, and nothing ever type checks them.
static void fnCallDemandCandidatesWith(INode *binding, int sigonly);

void fnCallDemandCandidates(INode *binding) {
    fnCallDemandCandidatesWith(binding, 0);
}

// As fnCallDemandCandidates, but a candidate not yet analyzed has its signature
// checked and no more: matching a type to a trait's requirement compares
// signatures only, and a body checked from inside that match can read a type
// whose instantiation the match is part of (row 1103). The body is checked in
// its own walk, as any function's is.
void fnCallDemandSignatures(INode *binding) {
    fnCallDemandCandidatesWith(binding, 1);
}

static void fnCallDemandCandidatesWith(INode *binding, int sigonly) {
    INode **candp;
    uint32_t cnt;
    if (binding->tag == FnDclTag) {
        candp = &binding;
        cnt = 1;
    }
    else if (binding->tag == FnOverloadDclTag) {
        Nodes *overloads = ((FnOverloadDclNode*)binding)->overloads;
        candp = &nodesGet(overloads, 0);
        cnt = overloads->used;
    }
    else
        return;
    while (cnt--) {
        INode *cand = *candp++;
        // A generic method an instance copied without its signature: a use asks for it
        if (cand->tag == FnDclTag)
            fnSigDemand((FnDclNode*)cand);
        INode *owner = inodeGetOwner(cand);
        if ((cand->flags & (TypeChecked | TypeChecking)) || owner == NULL
            || (owner->tag != StructTag && owner->tag != ModuleTag))
            continue;
        TypeCheckState tstate;
        tstate.typenode = owner->tag == StructTag ? owner : NULL;
        tstate.fn = NULL;
        tstate.scope = 0;
        tstate.extend = NULL;
        if (sigonly && cand->tag == FnDclTag)
            fnDclSigDemand(&tstate, (FnDclNode*)cand);
        else
            inodeTypeCheckAny(&tstate, &cand);
    }
}

static int fnCallPlaceAsMut(TypeCheckState *pstate, INode **placep);

// The method the call selects, counting the lending of a plain value to a '&T'
// parameter (borrowLendMatches) where 'lend' asks. Lending is counted only while
// selecting, never while anything is type checked
static FnDclNode *fnCallFind(int lend, INode *foundnode, INode **self, Nodes *args, enum OverloadMatch *status) {
    borrowLendSelecting(lend);
    FnDclNode *selected = iNsTypeFindMethod(foundnode, self, args, status);
    borrowLendSelecting(0);
    return selected;
}

// A receiver held as a value -- 'v.push(x)' for a 'var v: List[i64]' -- reaches
// a method that declared 'self: &' or 'self: &mut' by being borrowed, as though
// '(&v).len()' or '(&mut v).push(x)' had been written: "Cone will automatically
// transform 'self' to a mutable borrowed reference" (doc/manual/
// safe-types.html#self, "Coercing a method's self"), as lval operators already
// do. Asked only when no candidate accepts the receiver as it is, so a method
// taking 'self' by value is always preferred, and never of a receiver that is
// already a reference or a pointer: a pointer is not borrowed from.
//
// The weakest borrow a candidate accepts is taken: 'ro' first, so a 'self: &'
// method borrows for reading even from a mutable variable, then 'mut', then
// 'uni' (a 'self: &uni' method, which a local lends as '&uni' does). The
// borrow is made by borrowMutRef, so its permission and lifetime are the ones a
// hand-written '&mut v' gets: a 'self: &mut' method on an immutable variable is
// ErrorBadPerm. A temporary is borrowed where it is, as '&' of it is, and
// lives to the end of its statement (borrowTempRef).
// Returns the selected method, with the borrow now the receiver, or NULL.
static FnDclNode *fnCallBorrowReceiver(TypeCheckState *pstate, FnCallNode *callnode, INode *foundnode,
        enum OverloadMatch *status, int lend) {
    INode *obj = callnode->objfn;
    INode *objtype = iexpGetTypeDcl(obj);
    // A reference is passed as it is, but for an owner (not a borrow) of the type: a
    // method declaring 'self: &Uni[str]' (fnDclTypeCheck) takes the borrow of the owner
    INode *ownerof = objtype->tag == RefTag && itypeGetTypeDcl(((RefNode*)objtype)->region) != borrowRef
        ? itypeGetTypeDcl(((RefNode*)objtype)->vtexp) : NULL;
    if (ownerof ? !isMethodType(ownerof)
        : (fnCallIsRefReceiver(objtype) || objtype->tag == PtrTag || !(isMethodType(objtype) || objtype->tag == ArrayTag)))
        return NULL;
    // '(*p).push(x)' written on a pointer is the pointer's own business: the
    // borrow would be '&mut *p', a reference made from a pointer
    if (obj->tag == DerefTag && iexpGetTypeDcl(((StarNode*)obj)->vtexp)->tag == PtrTag)
        return NULL;
    // A type declaring Immutable has 'self: &' as 'self: &imm', which a 'ro'
    // borrow is not accepted as, so 'imm' is tried between the two
    // A method declaring 'self: &uni' is reached last: a local is unique, so
    // lending it 'uni' is the one borrow left, and the borrow keeps every other
    // name from reaching it while the call runs (doc/manual/mem-permissions.html#fromuni,
    // "From uni, for a while")
    PermNode *perms[4];
    int nperms = 0;
    perms[nperms++] = roPerm;
    if (itypeIsImmutable(objtype))
        perms[nperms++] = immPerm;
    perms[nperms++] = mutPerm;
    perms[nperms++] = uniPerm;
    for (int i = 0; i < nperms; ++i) {
        INode *perm = newPermUseNode(perms[i]);
        INode *probe = newBorrowMutRef(obj, objtype, perm);
        enum OverloadMatch probestatus;
        FnDclNode *selected = fnCallFind(lend, foundnode, &probe, callnode->args, &probestatus);
        if (selected == NULL) {
            if (probestatus == OverloadAmbiguous) {
                *status = probestatus;
                return NULL;
            }
            continue;
        }
        if (iexpIsLval(obj)) {
            // 'u.fields[i].adv.push(x)': a place checked for reading, reached
            // through an index, is lent mutably to a method that writes it
            if (perms[i] == mutPerm || perms[i] == uniPerm) {
                INode *lvalperm = (INode*)immPerm;
                uint16_t scope = 0;
                iexpGetLvalInfo(obj,&lvalperm, &scope);
                if (!(permGetFlags(lvalperm) & MayWrite))
                    fnCallPlaceAsMut(pstate, &callnode->objfn);
            }
            borrowMutRef(&callnode->objfn, objtype, perm);
        }
        // A temporary lives to the end of the statement being checked. The isTrue a
        // coercion to bool injects is lowered with the state of the check under way
        // (iexpCoerceCondition), and Option's and Result's borrow their receiver by it
        else
            borrowTempRef(&callnode->objfn, objtype, perm, borrowTempScope(pstate));
        return selected;
    }
    return NULL;
}

// The borrow a '<-' list takes of its receiver, once, for every entry
// (contentsLowerEntries). Each entry is then applied through that borrow and
// takes from it what its own method's 'self' declares, as one '<-' on a value
// does (fnCallBorrowReceiver), so the borrow need only be as strong as the
// strongest 'self' among the type's '<-' methods, and never stronger than
// the receiver permits:
// - every '<-' takes 'self: &mut': mutable, as it always was (an immutable
//   receiver is refused by the borrow itself);
// - none does: read-only ('imm' for a type declaring Immutable, which a 'ro'
//   borrow is not accepted as), so an immutable receiver is appended to
//   through a method that only reads it;
// - some do: mutable where the receiver may be written, read-only otherwise,
//   so an entry whose method needs the write is the one refused.
// - every writing '<-' takes 'self: &uni' (none a shared '&mut' or by value), and the place lends
//   '&uni' (borrowLocalLendsUni: a 'var' local or part of one): unique, so each entry's method is
//   handed '&uni'; a place that cannot lend it gets the cases above.
// A '<-' whose signature is not a method's of known 'self' counts as mutable.
PermNode *fnCallAppendBorrowPerm(INode *lval, INode *colltype) {
    INode *found = isMethodType(colltype) ? iNsTypeFindFnField((INsTypeNode*)colltype, lessDashName) : NULL;
    if (found)
        found = aliasDclResolve(found);
    if (found == NULL || !iexpIsLval(lval))
        return mutPerm;
    INode **candp = &found;
    uint32_t ncand = 1;
    if (found->tag == FnOverloadDclTag) {
        candp = &nodesGet(((FnOverloadDclNode*)found)->overloads, 0);
        ncand = ((FnOverloadDclNode*)found)->overloads->used;
    }
    else if (found->tag != FnDclTag)
        return mutPerm;
    int wantsmut = 0, wantsro = 0, wantsshared = 0;
    while (ncand--) {
        FnDclNode *cand = (FnDclNode*)*candp++;
        int mut = 1;
        int uni = 0;
        if (cand->vtype->tag == FnSigTag && ((FnSigNode*)cand->vtype)->parms->used > 0) {
            INode *selftype = ((IExpNode*)nodesGet(((FnSigNode*)cand->vtype)->parms, 0))->vtype;
            if (selftype->tag == RefTag) {
                mut = (permGetFlags(((RefNode*)selftype)->perm) & MayWrite) != 0;
                uni = itypeGetTypeDcl(((RefNode*)selftype)->perm) == (INode*)uniPerm;
            }
        }
        if (mut)
            wantsmut = 1;
        else
            wantsro = 1;
        if (mut && !uni)
            wantsshared = 1;
    }
    INode *lvalperm = (INode*)immPerm;
    uint16_t scope = 0;
    iexpGetLvalInfo(lval,&lvalperm, &scope);
    // No writing '<-' needs a shared '&mut': lend '&uni' where the place may (as '&uni x' does)
    if (wantsmut && !wantsshared && borrowLocalLendsUni(lval, lvalperm, scope, (INode*)uniPerm))
        return uniPerm;
    if (wantsmut && !wantsro)
        return mutPerm;
    if (wantsmut && (permGetFlags(lvalperm) & MayWrite))
        return mutPerm;
    return itypeIsImmutable(colltype) ? immPerm : roPerm;
}

// An operand of an enum's '==' is lent to the comparison, read-only, where it
// lies: a value is borrowed (a temporary, to the end of its statement), and a
// reference is passed as it is. Nothing is copied or moved into the comparison,
// so an enum that moves is compared as one that copies is.
static void fnCallLendEnumOperand(TypeCheckState *pstate, INode **operandp) {
    INode *type = iexpGetTypeDcl(*operandp);
    if (fnCallIsRefReceiver(type) || type->tag == PtrTag)
        return;
    INode *perm = newPermUseNode(roPerm);
    if (iexpIsLval(*operandp))
        borrowMutRef(operandp, type, perm);
    else
        borrowTempRef(operandp, type, perm, borrowTempScope(pstate));
}

// Is this operand an empty variant of 'enumnode' that is plain to read: a
// construction written out or a variable holding one? Its value is then known
// but for nothing, and a comparison need not evaluate it.
static StructNode *fnCallEmptyVariantOperand(INode *operand, StructNode *enumnode) {
    if (operand->tag != TypeLitTag && !nameUseNames(operand, VarDclTag))
        return NULL;
    INode *type = iexpGetTypeDcl(operand);
    if (type->tag != StructTag || (type->flags & (EnumType | TraitType)) || !(type->flags & HasTagField)
        || structBaseTraitDcl((StructNode*)type) != enumnode || structVariantCarriesFields((StructNode*)type))
        return NULL;
    return (StructNode*)type;
}

// The test a comparison with an empty variant is, set by fnCallLowerEnumTagTest
// and put in the call's place by fnCallTypeCheck, which holds where the call is
static FnCallNode *fnCallTagTestFor = NULL;
static INode *fnCallTagTest = NULL;

// '==' on an enum where either operand is statically an empty variant of it
// ('x == None', 'event == Lamp.Off'): the other operand is that variant or
// is not, so the comparison asks the tag alone, whatever the other variants
// carry, as 'x is &None' does of a borrow. The other operand is the enum or one of
// its variants (a variable holding the first 'let s = Size.Large; s == Size.Large'),
// a value or a borrow of it. Two operands that both carry fields
// are not asked this way (fnCallLowerEnumEq). Lowers the call to the test, left
// for fnCallTypeCheck to put in its place, and answers 1; answers 0, touching
// nothing, where the comparison is not of that shape.
static int fnCallLowerEnumTagTest(TypeCheckState *pstate, FnCallNode *callnode, StructNode *enumnode) {
    if (callnode->args == NULL || callnode->args->used != 1)
        return 0;
    INode *left = callnode->objfn;
    INode *right = nodesGet(callnode->args, 0);
    if (!isExpNode(left) || !isExpNode(right))
        return 0;
    StructNode *variant = fnCallEmptyVariantOperand(right, enumnode);
    INode *tested = left;
    if (variant == NULL) {
        variant = fnCallEmptyVariantOperand(left, enumnode);
        tested = right;
    }
    if (variant == NULL)
        return 0;
    // The tested operand is the enum itself, a value or a borrow of it
    INode *ttype = iexpGetTypeDcl(tested);
    INode *theld = ttype->tag == RefTag && itypeGetTypeDcl(((RefNode*)ttype)->region) == borrowRef
        ? itypeGetTypeDcl(((RefNode*)ttype)->vtexp) : ttype;
    int isenum = theld == (INode*)enumnode || structVariantEnum(theld) == enumnode;
    if (!isenum)
        return 0;
    fnCallLendEnumOperand(pstate, &tested);
    INode *vref = (INode*)newRefNodeFull(RefTag, (INode*)callnode, (INode*)borrowRef, newPermUseNode(roPerm),
        newNameUseFromDclNode((INode*)variant, (INode*)callnode));
    CastNode *test = newIsNode(tested, vref);
    inodeLexCopy((INode*)test, (INode*)callnode);
    if (!itypeTypeCheck(pstate, &test->typ))
        return 0;
    test->vtype = (INode*)boolType;
    callnode->vtype = (INode*)boolType;
    fnCallTagTestFor = callnode;
    fnCallTagTest = (INode*)test;
    return 1;
}

// '==' on an enum where a variant carries fields: tags first, then the variant's
// own '==' on the two payloads (doc/manual/guide-enums.html#compare, "Comparing enum values"). The
// comparison is a function the compiler gave the enum (structSetEnumEqFn), made
// when every variant that carries fields declares a '==', and the call becomes a
// call of it on the two operands lent. Where one does not, the call is refused
// here, naming the first variant that has none and what it carries.
static void fnCallLowerEnumEq(TypeCheckState *pstate, FnCallNode *callnode, StructNode *enumnode) {
    if (fnCallLowerEnumTagTest(pstate, callnode, enumnode))
        return;
    FnDclNode *eqfn = structEnumEqFn(enumnode);
    if (eqfn == NULL) {
        StructNode *lacking = structEnumVariantWithoutEq(enumnode);
        if (lacking == NULL) {
            errorUnreachable((INode*)callnode, "an enum's '==' with no variant lacking one and no comparison made");
            callnode->vtype = errorType;
            return;
        }
        char carries[200] = "";
        size_t used = 0;
        INode **fldp;
        uint32_t cnt;
        for (nodelistFor(&lacking->fields, cnt, fldp)) {
            FieldDclNode *field = (FieldDclNode*)*fldp;
            if (field->flags & (IsTagField | IsMixin) || used + 40 >= sizeof(carries))
                continue;
            // (what a variant declared as a type holds has no name, only a type)
            if (field->namesym == payloadName)
                used += snprintf(carries + used, sizeof(carries) - used, "%s%s", used ? ", " : "",
                    itypeName(field->vtype));
            else
                used += snprintf(carries + used, sizeof(carries) - used, "%s%s %s", used ? ", " : "",
                    &field->namesym->namestr, itypeName(field->vtype));
        }
        errorMsgNode((INode*)callnode, ErrorEnumEquality,
            "`==` and `!=` on %s compare the variants' own `==`, and %s carries a payload (%s) and declares none. Give %s a `==` taking another %s, or use 'match' to recover the variant.",
            &enumnode->namesym->namestr, &lacking->namesym->namestr, carries,
            &lacking->namesym->namestr, &lacking->namesym->namestr);
        callnode->vtype = errorType;
        return;
    }
    fnCallDemandCandidates((INode*)eqfn);
    fnCallLendEnumOperand(pstate, &callnode->objfn);
    fnCallLendEnumOperand(pstate, &nodesGet(callnode->args, 0));
    nodesInsert(&callnode->args, callnode->objfn, 0);
    callnode->objfn = newNameUseFromDclNode((INode*)eqfn, (INode*)callnode);
    callnode->methfld = NULL;
    callnode->vtype = unknownType;
    fnCallFinalizeArgs(pstate, callnode);
}

// An index lowered to a call of its type's '[]': the call, or NULL for any
// other link of a place
static FnCallNode *fnCallLoweredIndex(INode *link) {
    if (link->tag != FnCallTag)
        return NULL;
    FnCallNode *index = (FnCallNode*)link;
    if (!(index->flags & FlagIndex) || (index->flags & (FlagBorrow | FlagRange))
        || index->args == NULL || index->args->used == 0 || !isNameUseNode(index->objfn))
        return NULL;
    return index;
}

// The mutable borrow of the element a lowered index reads, lowered from the
// index's receiver and arguments as they were checked, as '&mut x[i]' is; or
// NULL, leaving the index as it was, where the type declares no '&[]' or the
// receiver may not be borrowed mutably. The place the receiver is reached
// through, 'a[g].b' of 'a[g].b[i]', is made mutable first, link by link.
static INode *fnCallMutIndex(TypeCheckState *pstate, FnCallNode *index) {
    INode **placep = &nodesGet(index->args, 0);
    if ((*placep)->tag == BorrowTag)
        placep = &((RefNode*)*placep)->vtexp;
    INode *recvtype = iexpGetTypeDcl(*placep);
    INode *held = recvtype->tag == RefTag ? itypeGetTypeDcl(((RefNode*)recvtype)->vtexp) : recvtype;
    if (held->tag != StructTag)
        return NULL;
    INode *refindex = aliasDclResolve(iNsTypeFindFnField((INsTypeNode*)held, refIndexName));
    if (refindex == NULL || (refindex->tag != FnDclTag && refindex->tag != FnOverloadDclTag))
        return NULL;
    fnCallPlaceAsMut(pstate, placep);
    INode *recv = *placep;
    // Only where a mutable borrow of the receiver would be allowed
    if (recvtype->tag == RefTag) {
        if (!(permGetFlags(((RefNode*)recvtype)->perm) & MayWrite))
            return NULL;
    }
    else {
        INode *lvalperm = (INode*)immPerm;
        uint16_t scope = 0;
        // (a place reached through an element's borrow has no variable at its root)
        if (!iexpIsLval(recv))
            return NULL;
        iexpGetLvalInfo(recv, &lvalperm, &scope);
        if (!(permGetFlags(lvalperm) & MayWrite))
            return NULL;
    }
    FnCallNode *mutindex = newFnCallLower((INode*)index, recv, index->args->used);
    mutindex->flags |= FlagIndex | FlagBorrow;
    mutindex->methfld = (INode*)newMemberUseNode(refIndexName);
    inodeLexCopy(mutindex->methfld, (INode*)index);
    INode **argsp;
    uint32_t cnt;
    uint32_t at = 0;
    for (nodesFor(index->args, cnt, argsp)) {
        if (at++ > 0)
            nodesAdd(&mutindex->args, *argsp);
    }
    if (fnCallLowerMethod(pstate, mutindex) != 1)
        return NULL;
    return (INode*)mutindex;
}

// A type-checked place, 'a[g].b[i].n', that is to be written through, made
// mutable where it was checked for reading: every index in its chain of field
// accesses, dereferences and indexes that lends its element read-only, and whose
// type declares '&[]', is lowered again to lend it mutably (fnCallMutIndex).
// Nothing is changed that cannot be, so a place that is not mutable stays as
// checked. Answers whether anything was.
static int fnCallPlaceAsMut(TypeCheckState *pstate, INode **placep) {
    INode *place = *placep;
    switch (place->tag) {
    case DerefTag:
        return fnCallPlaceAsMut(pstate, &((StarNode*)place)->vtexp);
    case FldAccessTag:
    case ArrIndexTag:
        return fnCallPlaceAsMut(pstate, &((FnCallNode*)place)->objfn);
    case FnCallTag: {
        FnCallNode *index = fnCallLoweredIndex(place);
        INode *mutindex = index ? fnCallMutIndex(pstate, index) : NULL;
        if (mutindex == NULL)
            return 0;
        *placep = mutindex;
        return 1;
    }
    default:
        return 0;
    }
}

// The receiver of 'x[i].m()' is the element 'x[i]' lent by the type's '[]',
// a read-only borrow. Where no 'm' takes that, and the type declares '&[]'
// and 'x' may be borrowed mutably, the index is lowered again as '&mut x[i]'
// is, from its receiver and arguments as they were checked, and becomes the
// receiver: the element's mutable borrow, as an assignment's index is in set
// position (assignTypeCheck). Answers whether it did.
static int fnCallIndexAsMut(TypeCheckState *pstate, FnCallNode *callnode) {
    FnCallNode *index = fnCallLoweredIndex(callnode->objfn);
    INode *mutindex = index ? fnCallMutIndex(pstate, index) : NULL;
    if (mutindex == NULL)
        return 0;
    callnode->objfn = mutindex;
    return 1;
}

// A virtual dispatch reaches a member through its slot in the trait's vtable,
// and the vtable holds public members only (structMakeVtable): a private member
// is not a requirement an implementer meets, so there is nothing to load for
// it. Module-wide privacy lets the trait's own module name it through any
// value, a virtual reference included, so the call is refused here, the member
// and the trait named. Not where the virtual reference is made: one that never
// reaches the private member is sound. A member already refused as not visible
// is not reported twice. The call is still lowered as it would have been, so
// its type is the member's and nothing around it reports a consequence; the
// error keeps generation, which would read the slot index, from running.
static void fnCallPrivateVtable(FnCallNode *callnode, INode *member, INode *trait, int notpublic) {
    if (!(callnode->flags & FlagVDisp) || notpublic || !inodeIsPrivate(member))
        return;
    Name *name = member->tag == FieldDclTag ? ((FieldDclNode*)member)->namesym : ((FnDclNode*)member)->namesym;
    Name *traitname = ((StructNode*)trait)->namesym;
    // An enum's method is dispatched on the variant through a plain reference
    // too (fnCallLowerTraitMethod), by the same vtable
    if (trait->flags & EnumType)
        errorMsgNode((INode*)callnode, ErrorPrivateVtable,
            "`%s` is private, so %s's vtable has no slot for it, and a call dispatched on the variant goes through that vtable. Declare it 'pub' in %s.",
            &name->namestr, &traitname->namestr, &traitname->namestr);
    else
        errorMsgNode((INode*)callnode, ErrorPrivateVtable,
            "`%s` is private, so %s's vtable has no slot for it and it cannot be reached through a virtual reference. Declare it 'pub' in %s.",
            &name->namestr, &traitname->namestr, &traitname->namestr);
}

// An integer's or bool's 'hash(self, h &uni Hasher)', which core's Hash requires
// of every type that is Hash (corenumber.c, nbrAddHashMethods). It is no function:
// the call becomes core's 'h.writeU64(bits)', the value converted to a u64, the
// sign extended for a signed integer. The receiver is the value, already
// selected, and the one argument is the hasher. Answers the method the call is
// now to, or NULL after reporting that core's Hasher lacks it.
static FnDclNode *fnCallHashNumber(FnCallNode *callnode, FnDclNode *selected) {
    FnSigNode *sig = (FnSigNode*)selected->vtype;
    VarDclNode *hparm = (VarDclNode*)nodesGet(sig->parms, 1);
    INode *hasher = itypeGetTypeDcl(((RefNode*)itypeGetTypeDcl(hparm->vtype))->vtexp);
    INode *write = hasher->tag == StructTag ? iNsTypeFindFnField((INsTypeNode*)hasher, writeU64Name) : NULL;
    if (write == NULL || write->tag != FnDclTag) {
        errorMsgNode((INode*)callnode, ErrorNoMbr,
            "core's Hasher has no `writeU64`, which an integer's `hash` feeds its bits through.");
        callnode->vtype = errorType;
        return NULL;
    }
    fnCallDemandCandidates(write);
    INode *bits = (INode*)newConvCastNode(callnode->objfn, (INode*)u64Type);
    inodeLexCopy(bits, callnode->objfn);
    callnode->objfn = nodesGet(callnode->args, 0);
    callnode->args = newNodes(1);
    nodesAdd(&callnode->args, bits);
    return (FnDclNode*)write;
}

// A number's, bool's or char's 'toText(self, out &uni TextOut)' (corenumber.c,
// nbrAddTextMethods). It is no function: the call becomes the TextOut method that
// writes that kind of value, 'out.putI64(i64.from(x))' for a signed integer,
// putU64 for an unsigned, putF32 and putF64, putBool and putChar, the value
// converted to the type the method takes. The receiver is the value, already
// selected, and the one argument is the writer. Answers the method the call is
// now to, or NULL after reporting that core's TextOut lacks it.
static FnDclNode *fnCallTextNumber(FnCallNode *callnode, FnDclNode *selected) {
    FnSigNode *sig = (FnSigNode*)selected->vtype;
    VarDclNode *oparm = (VarDclNode*)nodesGet(sig->parms, 1);
    INode *textout = itypeGetTypeDcl(((RefNode*)itypeGetTypeDcl(oparm->vtype))->vtexp);
    INode *valtype = iexpGetTypeDcl(callnode->objfn);
    while (valtype->tag == RefTag)
        valtype = itypeGetTypeDcl(((RefNode*)valtype)->vtexp);
    const char *method = "putBool";
    INode *to = NULL;
    if (valtype == (INode*)boolType)
        method = "putBool";
    else if (valtype == (INode*)charType)
        method = "putChar";
    else if (valtype == (INode*)f32Type)
        method = "putF32";
    else if (valtype == (INode*)f64Type)
        method = "putF64";
    else if (valtype->tag == IntNbrTag) {
        method = "putI64";
        to = (INode*)i64Type;
    }
    else {
        method = "putU64";
        to = (INode*)u64Type;
    }
    INode *write = textout->tag == StructTag ? iNsTypeFindFnField((INsTypeNode*)textout, nametblFind((char*)method, strlen(method))) : NULL;
    if (write == NULL || write->tag != FnDclTag) {
        errorMsgNode((INode*)callnode, ErrorNoMbr,
            "core's TextOut has no `%s`, which a number's `toText` writes its text through.", method);
        callnode->vtype = errorType;
        return NULL;
    }
    fnCallDemandCandidates(write);
    INode *val = callnode->objfn;
    // The number itself, read through any borrow of it
    while (iexpGetTypeDcl(val)->tag == RefTag && derefInject(&val))
        ;
    if (to != NULL && valtype != to) {
        val = (INode*)newConvCastNode(val, to);
        inodeLexCopy(val, callnode->objfn);
    }
    callnode->objfn = nodesGet(callnode->args, 0);
    callnode->args = newNodes(1);
    nodesAdd(&callnode->args, val);
    return (FnDclNode*)write;
}

// The body 'Array[T]' of an element type T: an instance of the generic struct
// core declares, whose methods (core.cone) an array, a reference to one and a
// slice call. NULL if core has not declared it or it could not be made.
INode *fnCallArrayBody(TypeCheckState *pstate, INode *errnode, INode *elem) {
    if (arrayTypeDcl->genericinfo == NULL)
        return NULL;
    FnCallNode *body = newFnCallNode(newNameUseFromDclNode((INode*)arrayTypeDcl, errnode), 1);
    inodeLexCopy((INode*)body, errnode);
    body->flags |= FlagIndex;
    nodesAdd(&body->args, elem);
    INode *bodytype = (INode*)body;
    if (!itypeTypeCheck(pstate, &bodytype))
        return NULL;
    INode *dcl = itypeGetTypeDcl(bodytype);
    return isMethodType(dcl) ? dcl : NULL;
}

// The body of an array's or a slice's element type, if it has a method of this
// name. NULL where the receiver is none of those or the body has none.
static INode *fnCallSliceBodyOf(TypeCheckState *pstate, FnCallNode *callnode) {
    if (callnode->methfld == NULL || !isNameUseNode(callnode->methfld) || arrayTypeDcl->genericinfo == NULL)
        return NULL;
    INode *type = iexpGetDerefTypeDcl(callnode->objfn);
    INode *elem;
    if (type->tag == ArrayRefTag)
        elem = ((RefNode*)type)->vtexp;
    else if (type->tag == ArrayTag) {
        // An array's length is its type's, not a member of the value: 'len' stays a slice's
        if (((NameUseNode*)callnode->methfld)->namesym == lenName)
            return NULL;
        elem = arrayElemType(type);
    }
    else
        return NULL;
    INode *dcl = fnCallArrayBody(pstate, (INode*)callnode, elem);
    if (dcl == NULL)
        return NULL;
    INode *found = iNsTypeFindFnField((INsTypeNode*)dcl, ((NameUseNode*)callnode->methfld)->namesym);
    return found != NULL && found->tag != StructTag && (found->flags & FlagMethFld) ? dcl : NULL;
}

static int fnCallLowerMethodOn(TypeCheckState *pstate, FnCallNode *callnode, INode *bodytype);
static void fnCallReadThroughRefs(FnCallNode *node);
int fnCallLowerTraitMethod(TypeCheckState *pstate, FnCallNode *callnode, INode *objdereftype);

// Does reading this expression do nothing but name a place: a variable, a
// field or element of one, a dereference of one? The count of an array is its
// type's, so '.len' never reads the array, and a receiver that runs code
// ('make().items.len') would have that code silently dropped.
static int fnCallIsQuietPlace(INode *node) {
    switch (node->tag) {
    case NameUseTag:
    case ULitTag:
    case FLitTag:
    case StringLitTag:
        return 1;
    case DerefTag:
        return fnCallIsQuietPlace(((StarNode*)node)->vtexp);
    case BorrowTag:
        return fnCallIsQuietPlace(((RefNode*)node)->vtexp);
    case ArrayLitTag: {
        ArrayNode *lit = (ArrayNode*)node;
        INode **elemp;
        uint32_t cnt;
        for (nodesFor(lit->elems, cnt, elemp))
            if (!fnCallIsQuietPlace(*elemp))
                return 0;
        return 1;
    }
    case FldAccessTag:
        return fnCallIsQuietPlace(((FnCallNode*)node)->objfn);
    case ArrIndexTag: {
        FnCallNode *index = (FnCallNode*)node;
        INode **argp;
        uint32_t cnt;
        if (!fnCallIsQuietPlace(index->objfn))
            return 0;
        if (index->args)
            for (nodesFor(index->args, cnt, argp))
                if (!fnCallIsQuietPlace(*argp))
                    return 0;
        return 1;
    }
    default:
        return 0;
    }
}

// 'a.len' on an array: the count its type states, a 'usize' constant standing
// where the call stood (nothing is read at run time). Answers 0, changing
// nothing, where the call is not a '.len' of an array of one dimension's count.
static int fnCallLowerArrayLen(FnCallNode **nodep, INode *arraytype) {
    FnCallNode *node = *nodep;
    if (node->methfld == NULL || !isNameUseNode(node->methfld)
        || ((NameUseNode*)node->methfld)->namesym != lenName
        || (node->args != NULL && node->args->used > 0)
        || (node->flags & (FlagIndex | FlagOperator | FlagBorrow | FlagRange))
        || arraytype->tag != ArrayTag || ((ArrayNode*)arraytype)->dimens->used != 1)
        return 0;
    if (!fnCallIsQuietPlace(node->objfn)) {
        errorMsgNode((INode*)node, ErrorBadArray,
            "The length of an array is its type's, so '.len' reads no value, and this receiver runs code that would be dropped: name the array in a variable first.");
        node->vtype = errorType;
        return 1;
    }
    ULitNode *count = newULitNodeTC(arrayDim1(arraytype), (INode*)usizeType);
    inodeLexCopy((INode*)count, (INode*)node);
    *((INode**)nodep) = (INode*)count;
    return 1;
}

// A method called on an array, a reference to one or a slice, lowered against
// core's 'Array[T]' for its element type. Answers 0, changing nothing, where
// the body has no such method.
static int fnCallLowerSliceMethod(TypeCheckState *pstate, FnCallNode *callnode) {
    INode *bodytype = fnCallSliceBodyOf(pstate, callnode);
    if (bodytype == NULL)
        return 0;
    return fnCallLowerMethodOn(pstate, callnode, bodytype);
}

// Does a value of this type copy freely: a number, bool, char, or a plain struct
// or enum with no finalizer and no owner? Reading one through a borrow is a copy
// and moves nothing, which is what lets an operator take the value of a borrow
// without a '*'. A type that moves (a String, a list, anything with a 'final'),
// a trait other than an enum, and text are never read through that way.
static int fnCallCopiesFreely(INode *type) {
    INode *dcl = itypeGetTypeDcl(type);
    if (!isMethodType(dcl) || itypeIsMove(dcl))
        return 0;
    return !((dcl->flags & TraitType) && !(dcl->flags & EnumType));
}

// Is this type a borrow of a value that copies freely, so that an operator
// wanting the value may read through an operand of it? Only a borrow: an owner
// (Uni, Rc), a key and a lock-managed reference reach their value in ways of their own.
static int fnCallBorrowTypeReadsThrough(INode *type) {
    if (type->tag != RefTag)
        return 0;
    RefNode *ref = (RefNode*)type;
    if (itypeGetTypeDcl(ref->region) != borrowRef || permIsLock(ref->perm) || lifeIsKey(type) || refIsFat(ref))
        return 0;
    // A borrow of a borrow reads through every level to the value, so long as
    // every level is itself a borrow that reads through ('&&i64')
    INode *held = itypeGetTypeDcl(ref->vtexp);
    if (held->tag == RefTag)
        return fnCallBorrowTypeReadsThrough(held);
    return fnCallCopiesFreely(ref->vtexp);
}

static int fnCallBorrowReadsThrough(INode *operand) {
    return fnCallBorrowTypeReadsThrough(iexpGetTypeDcl(operand));
}

// Read an operand that fnCallBorrowReadsThrough accepted through every level of
// borrow, to the value. Answers whether it read through any.
static int fnCallReadThroughAll(INode **operandp) {
    int read = 0;
    while (iexpGetTypeDcl(*operandp)->tag == RefTag && derefInject(operandp))
        read = 1;
    return read;
}

// Returns 1 when lowered, 0 when the receiver's type supports no methods at all
// (so the caller may try another way), and -1 when a diagnostic was reported.
int fnCallLowerMethod(TypeCheckState *pstate, FnCallNode *callnode) {
    return fnCallLowerMethodOn(pstate, callnode, NULL);
}

// The same, finding the method in 'bodytype' where that is not NULL, the type
// whose methods a receiver that has none of its own (an array) reaches
static int fnCallLowerMethodOn(TypeCheckState *pstate, FnCallNode *callnode, INode *bodytype) {
    // A number beside a vector in an operator is broadcast to a vector of its
    // lane type, on whichever side it is, so both are vectors from here on
    if (bodytype == NULL && vectorBroadcastOperand(pstate, callnode))
        return -1;
    INode *obj = callnode->objfn;
    // An ASCII character literal beside a byte is that byte, whichever side it is on
    if (callnode->flags & FlagOperator)
        litAdoptCharBesideByte(&callnode->objfn, callnode->args);
    // A number literal with no suffix, on the left of an operator whose other operand
    // has a number type, is that type: '0.5 - s' for an f64 's', '1 - n' for an i64
    // 'n'. Written on the right it takes the type by being the argument.
    if ((callnode->flags & FlagOperator) && callnode->args && callnode->args->used == 1
        && litIsUntypedNumber(callnode->objfn)) {
        INode *arg = nodesGet(callnode->args, 0);
        if (isExpNode(arg) && !litIsUntypedNumber(arg)) {
            INode *argtype = iexpGetTypeDcl(arg);
            // An operator reads through a borrow of a number: its number is the operand's type
            while (argtype->tag == RefTag && fnCallBorrowTypeReadsThrough(argtype))
                argtype = itypeGetTypeDcl(((RefNode*)argtype)->vtexp);
            if (litAdoptBesideOperand(&callnode->objfn, argtype))
                obj = callnode->objfn;
        }
    }
    assert(isNameUseNode(callnode->methfld));
    NameUseNode *methfld = (NameUseNode*)callnode->methfld;
    Name *methsym = methfld->namesym;

    INode *objdereftype = bodytype ? bodytype : iexpGetDerefTypeDcl(obj);
    if (!isMethodType(objdereftype)) {
        return 0;
    }
    structMembersUse(pstate, objdereftype, 0);

    // 'mask.select(a, b)' chooses between two vectors of any lane type, which
    // no signature can say
    if (objdereftype->tag == VectorTag && methsym == selectName) {
        vectorSelectLower(pstate, callnode);
        return callnode->vtype == errorType ? -1 : 1;
    }

    // 'a.join(b)' lays two vectors end to end, a vector of twice the lanes
    if (objdereftype->tag == VectorTag && methsym == joinName) {
        vectorJoinLower(pstate, callnode);
        return callnode->vtype == errorType ? -1 : 1;
    }

    // 'self.m()', m one of an actor's behaviours, is a send: its receiver
    // becomes the actor's handle, whose method sends m (selfActorSend)
    int send = selfActorSend(pstate, callnode, objdereftype);
    if (send < 0)
        return -1;
    if (send > 0) {
        obj = callnode->objfn;
        if (inodeIsError(obj)) {
            callnode->vtype = errorType;
            return -1;
        }
        objdereftype = iexpGetDerefTypeDcl(obj);
    }

    // Visibility is that of the binding the caller's name reaches: a method's
    // DclPrivate bit, or the 'pub' flag of a field or an overload name. A public
    // overload name may therefore select a private concrete candidate. A name
    // that binds nothing has no visibility to refuse, and is reported missing.
    // A private member is reached through 'self': the method's own, or a macro
    // method's, which its expansion has already replaced with the use site's
    // receiver (FlagSelfRecv). Anywhere in the module that declares the type it
    // is reached through any value of the type, because the module is the
    // privacy boundary for members as for names (structSeesPrivate).
    INode *foundnode = iNsTypeFindFnField((INsTypeNode*)objdereftype, methsym);
    // A type in the namespace -- an enum's variant, or 'Self' -- is a name of the
    // type and never a member of its values, so it is reported missing below and
    // has no visibility to refuse here
    if (foundnode && foundnode->tag == StructTag)
        foundnode = NULL;
    // A value of a variant reaches a method of its enum that takes the whole enum
    // ('self: &Lamp'): the variant has no copy of it, and its receiver is widened to
    // the enum. A method the variant declares or was given is its own, and is
    // found above.
    if (foundnode == NULL && objdereftype->tag == StructTag) {
        StructNode *enumdcl = structBaseTraitDcl((StructNode*)objdereftype);
        INode *wholemeth = enumdcl && (enumdcl->flags & EnumType)
            ? iNsTypeFindFnField((INsTypeNode*)enumdcl, methsym) : NULL;
        if (wholemeth && fnCallNamesTemplateMethod(wholemeth, 1) && !fnCallNamesMethod(wholemeth))
            foundnode = wholemeth;
        // A const of the enum is not reached through a variant's value either
        else if (wholemeth && wholemeth->tag == ConstDclTag)
            foundnode = wholemeth;
    }
    // A constant is the type's, never a value's (Jon, 22 Sep: a name folds on a
    // type, not on a field), so it is named through the type
    if (foundnode && foundnode->tag == ConstDclTag) {
        StructNode *consttype = (StructNode*)((ConstDclNode*)foundnode)->owner;
        errorMsgNode((INode*)callnode, ErrorConstViaValue,
            "`%s` is a const of the type %s, not of a value of it: write it through the type, `%s.%s`.",
            &methsym->namestr, &consttype->namesym->namestr, &consttype->namesym->namestr, &methsym->namestr);
        callnode->vtype = errorType;
        return -1;
    }
    int notpublic = foundnode && inodeIsPrivate(foundnode) && !(callnode->flags & FlagSelfRecv)
        && !(isNameUseNode(obj) && isExpNode(obj)
             && ((VarDclNode*)((NameUseNode*)obj)->dclnode)->namesym == selfName)
        && !structSeesPrivate(pstate, objdereftype);
    // The splice 'val.#f' of a type declared '@reflect' reaches the private field the loop described: the opt-in opens
    // reflection to any code, not plain access ('val.name' stays refused). A write follows the field's own permission
    if (notpublic && (methfld->flags & FlagSplice) && objdereftype->tag == StructTag && ((StructNode*)objdereftype)->reflect)
        notpublic = 0;
    // The loop 'each' builds over one of core's cursors reads the cursor's own fields (each.h)
    if (notpublic && (methfld->flags & FlagCursorField))
        notpublic = 0;
    // A generic's body calls through its bound: a type that declares the bound's
    // trait with 'is' has asserted the fit, and meets it from every module, its
    // private member of that name included (the bound itself was decided so,
    // structMemberHidden)
    if (notpublic && objdereftype->tag == StructTag
        && (genericBoundReachesMember((INode*)callnode, (StructNode*)objdereftype, methsym)
            || (pstate && pstate->fn && genericBoundReachesMember((INode*)pstate->fn, (StructNode*)objdereftype, methsym))))
        notpublic = 0;
    if (notpublic)
        errorMsgNode((INode*)callnode, ErrorNotPublic, "May not access the private method/field `%s`.", &methsym->namestr);
    // A method the type holds by folding is bound to an alias; the visibility
    // just checked was the alias's own, and everything from here on is the
    // method's. A folded field is a copy in the namespace directly.
    int folded = foundnode && foundnode->tag == AliasDclTag;
    if (folded)
        foundnode = aliasDclResolve(foundnode);
    if (!foundnode
        || !(foundnode->tag == FnDclTag || foundnode->tag == FnOverloadDclTag || foundnode->tag == FieldDclTag)
        || !(foundnode->flags & FlagMethFld)) {
        // A generic type's method this instance lacks, its 'where' clause unmet
        if (foundnode == NULL && genericReportAbsent((INode*)callnode, objdereftype, methsym))
            return -1;
        // An actor's handle carries its behaviours and nothing else: its state,
        // and its synchronous methods, run only inside it, are its own
        StructNode *state;
        INode *statemember = foundnode == NULL ? actorStateMember(objdereftype, methsym, &state) : NULL;
        if (statemember) {
            Name *actorname = ((StructNode*)objdereftype)->namesym;
            if (statemember->tag == FieldDclTag)
                errorMsgNode((INode*)callnode, ErrorNotPublic,
                    "`%s` is part of actor %s's private state, which only its own methods reach, one message at a time. Send it a behaviour that uses it.",
                    &methsym->namestr, &actorname->namestr);
            else
                errorMsgNode((INode*)callnode, ErrorNotPublic,
                    "`%s` is a synchronous method of actor %s's, run only inside the actor: its handle sends the actor's behaviours, declared 'async fn', and nothing else.",
                    &methsym->namestr, &actorname->namestr);
            return -1;
        }
        // A method every Iterator shares, asked of a type that has a 'next' and does
        // not declare it is one: fitting the trait gives a bound its cursor, and the
        // shared methods come only with the declaration
        if (foundnode == NULL && objdereftype->tag == StructTag && !(objdereftype->flags & TraitType)
            && iNsTypeFindFnField((INsTypeNode*)objdereftype, nametblFind("next", 4)) != NULL && pstate->fn) {
            INode *shared = coreIteratorTrait ? iNsTypeFindFnField((INsTypeNode*)coreIteratorTrait, methsym) : NULL;
            if (shared && shared->tag == FnDclTag && ((FnDclNode*)shared)->value != NULL) {
                Name *tname = ((StructNode*)objdereftype)->namesym;
                int declared = 0;
                StructNode *tnode = (StructNode*)objdereftype;
                INode **tp;
                uint32_t tcnt;
                if (tnode->traits)
                    for (nodesFor(tnode->traits, tcnt, tp))
                        if ((*tp)->tag == StructTag && ((StructNode*)*tp)->namesym == iteratorTraitName)
                            declared = 1;
                if (declared)
                    errorMsgNode((INode*)callnode, ErrorNoMbr,
                        "`%s` is a method of Iterator that %s's items do not qualify for: it is there only where its `where` clause holds of the items (`sum`, `min` and `max` want numbers, integers, f32 or f64), so a cursor that lends is mapped to values first, `map(x => *x)`.",
                        &methsym->namestr, &tname->namestr);
                else
                    errorMsgNode((INode*)callnode, ErrorNoMbr,
                        "`%s` is a method every Iterator shares, and %s has a `next` but does not declare itself one. Declare it to get the shared methods: `struct %s is Iterator[T]`, T being what `next` gives.",
                        &methsym->namestr, &tname->namestr, &tname->namestr);
                return -1;
            }
        }
        // A variant declared as a type holds its contents with no name to reach them by
        if (foundnode == NULL && objdereftype->tag == StructTag
            && structIsTypeVariant((StructNode*)objdereftype)) {
            StructNode *variant = (StructNode*)objdereftype;
            errorMsgNode((INode*)callnode, ErrorNoMbr,
                "`%s` is not a field of %s: %s is declared as a type, so what it holds has no field name. A pattern that binds it, as 'case let %s(n)', gives the %s.",
                &methsym->namestr, &variant->namesym->namestr, &variant->namesym->namestr,
                &variant->namesym->namestr, itypeName(structTypeVariantField(variant)->vtype));
            return -1;
        }
        if (foundnode == NULL && parallelViewNotFound(callnode, objdereftype, methsym))
            return -1;
        if (foundnode == NULL && objdereftype->tag == VectorTag && vectorMissingMember(callnode, objdereftype, methsym))
            return -1;
        errorMsgNode((INode*)callnode, ErrorNoMbr, "Method or field `%s` not found.", &methsym->namestr);
        return -1;
    }

    // Handle when methfld refers to a field
    if (foundnode->tag == FieldDclTag) {
        if (callnode->args != NULL)
            errorMsgNode((INode*)callnode, ErrorFldArgs, "May not provide arguments for a field access");
        fnCallPrivateVtable(callnode, foundnode, objdereftype, notpublic);

        // A folded copy is reached through the field it was folded through:
        // the receiver becomes the access to that field, and this node the
        // access to the copy on it, as if the path had been written out
        FieldDclNode *fld = (FieldDclNode*)foundnode;
        if (fld->hop)
            callnode->objfn = fnCallFieldAccess(callnode->objfn, fld->hop, (INode*)callnode);
        derefInject(&callnode->objfn);  // automatically deref any reference/ptr, if needed
        methfld->dclnode = foundnode;
        // A field's invariant lifetimes are the struct's own: read from a
        // value, they are the brands its type's use gives them
        callnode->vtype = methfld->vtype = lifeBrandField(((IExpNode*)callnode->objfn)->vtype,
            ((IExpNode*)foundnode)->vtype, (INode*)callnode);
        callnode->tag = FldAccessTag;
        fnCallUniFieldSeen(callnode, fld, (INode*)callnode);
        return 1;
    }

    // A folded method runs with the field it was folded through as its self:
    // the receiver becomes the access to that field before any candidate is
    // tried, and selection, borrowing and the permission checks then see the
    // receiver the method was declared for
    if (folded) {
        structFoldReceiver(pstate, (StructNode*)objdereftype, methsym, &callnode->objfn, (INode*)callnode);
        obj = callnode->objfn;
    }

    // A generic method is called through its instance: the one its written type
    // arguments name, already made and bound to the member (fnCallMethodTypeArgs,
    // or a bare name's substitution), or else the one its arguments infer. The
    // instance is then the one candidate, selected as any method is, so the
    // receiver is dereferenced or borrowed to fit its 'self'. A generic method
    // takes no overload name, so the name binds it alone.
    if (foundnode->tag == FnDclTag && ((FnDclNode*)foundnode)->genericinfo) {
        if (genericIsInstanceOf(methfld->dclnode, (FnDclNode*)foundnode))
            foundnode = methfld->dclnode;
        else
            foundnode = (INode*)genericMethodInstance(pstate, callnode, (FnDclNode*)foundnode, NULL,
                fnCallExpectFor(callnode));
        if (foundnode == NULL) {
            callnode->vtype = errorType;
            return -1;
        }
    }

    // A sink of the debug form takes each value piece as its toDebug, before any '<-'
    int debugsend = (methsym == lessDashName && (callnode->flags & FlagOpAssgn))
        ? textSendDebug(pstate, callnode, obj) : 0;
    if (debugsend) {
        if (callnode->vtype == errorType)
            return -1;
        // A toDebug the compiler writes is made now (debugfn.c), the call checked once with it
        // A built-in scalar's (number, bool, char: all Nbr types) is made by the hook; a
        // piece no overload of 'value' takes, such as a borrow of one, comes here as debugsend 1
        INode *dbgval = debugsend == 1 && callnode->objfn && isExpNode(callnode->objfn)
            ? iexpGetDerefTypeDcl(callnode->objfn) : NULL;
        if (debugsend == 2 || (dbgval && isNbr(dbgval))) {
            FnCallNode *dbg = callnode;
            if (fnCallDebugLower(pstate, &dbg, debugsend == 1)) {
                if (dbg != callnode)
                    *callnode = *dbg;
                return callnode->vtype == errorType ? -1 : 1;
            }
        }
        return fnCallLowerMethodOn(pstate, callnode, NULL);
    }

    // Test every candidate the name declares, without altering the call
    fnCallDemandCandidates(foundnode);
    // Selection runs first without lending a plain value to a '&T' parameter, and
    // only a call that nothing takes is asked again with it ('lend'), so no call
    // changes the method it runs
    enum OverloadMatch status;
    FnDclNode *selected;
    int lend = 0;
  select:
    shapeRefusedClear();
    selected = fnCallFind(lend, foundnode, &callnode->objfn, callnode->args, &status);

    // A receiver held through a reference or a pointer still satisfies a method that
    // declared 'self' by value, so dereference it and select again. That is a load and
    // a copy -- the same adjustment a field access already makes -- and nothing more:
    // no reference is manufactured here, and none ever is from a pointer (the borrow
    // retry below serves a value receiver). The retry runs only when no candidate
    // matched at all, so an ambiguity among the candidates the receiver already fits is
    // reported as such, and a set holding both a value and a reference candidate still
    // selects the reference one for a reference receiver.
    //
    // An operator written on a pointer is the one thing the retry does not reach.
    // An operation on a pointer is an operation on the pointer, and the dereference
    // has to be written, because the alternative is two lines that look alike doing
    // different things: a pointer declares its own '+', so 'p + 2' offsets it, while
    // it declares no '*', so 'p * 2' would quietly become '(*p) * 2'. It is an error
    // again, as it was in C. Only a pointer narrows. A reference's arithmetic
    // reaching the value's is by design, and so is its comparison, which
    // fnCallLowerRefCompare reads through on both sides before arriving here.
    int opOnPointer = (callnode->flags & FlagOperator) && iexpGetTypeDcl(obj)->tag == PtrTag;
    //
    // An operator reads through its other operand just the same: 'total + x' and
    // 'total += x' with 'x' a borrow of a number, 'x > 1', 'a == b' for plain
    // structs, take the value the borrow lends, as the receiver does. The
    // argument is read through only where it is a borrow of a value that copies
    // freely (fnCallBorrowReadsThrough), so nothing is ever moved out of a borrow,
    // and only after the operands as written found no candidate, so an operator
    // declared for references still takes them as they are. The receiver is
    // tried read through first, then both, then the argument alone, which is what
    // an operator-assign on a number needs: its receiver is the '&mut' it takes.
    if (selected == NULL && status == OverloadNone && !opOnPointer) {
        INode **argp = (callnode->flags & FlagOperator) && callnode->args && callnode->args->used == 1
            && fnCallBorrowReadsThrough(nodesGet(callnode->args, 0))
            ? &nodesGet(callnode->args, 0) : NULL;
        INode *arg = argp ? *argp : NULL;
        int objread = derefInject(&callnode->objfn);
        if (objread)
            selected = fnCallFind(lend, foundnode, &callnode->objfn, callnode->args, &status);
        if (selected == NULL && status == OverloadNone && argp) {
            fnCallReadThroughAll(argp);
            selected = fnCallFind(lend, foundnode, &callnode->objfn, callnode->args, &status);
            if (selected == NULL && status == OverloadNone && objread) {
                callnode->objfn = obj;
                selected = fnCallFind(lend, foundnode, &callnode->objfn, callnode->args, &status);
            }
            if (selected == NULL)
                *argp = arg;
        }
        if (selected == NULL)
            callnode->objfn = obj;  // a failed retry leaves the call as it was found
    }

    // A receiver held as a value reaches a method declaring 'self: &' or
    // 'self: &mut' by being borrowed (fnCallBorrowReceiver)
    if (selected == NULL && status == OverloadNone)
        selected = fnCallBorrowReceiver(pstate, callnode, foundnode, &status, lend);

    // An operator's argument that is a borrow of a value that copies freely is
    // read through for a receiver that has to be borrowed as well, 'print <- n'
    // for an 'n' borrowed by 'each': the read-through retry above ran with the
    // receiver as it is, which a method declaring 'self: &' does not accept, so
    // it is tried again here against the borrowed receiver. Reached only when
    // nothing accepted the arguments as written.
    if (selected == NULL && status == OverloadNone && !opOnPointer && (callnode->flags & FlagOperator)
        && callnode->args && callnode->args->used == 1 && fnCallBorrowReadsThrough(nodesGet(callnode->args, 0))) {
        INode **argp = &nodesGet(callnode->args, 0);
        INode *arg = *argp;
        if (fnCallReadThroughAll(argp)) {
            selected = fnCallBorrowReceiver(pstate, callnode, foundnode, &status, lend);
            if (selected == NULL)
                *argp = arg;
        }
    }

    // A comparison whose '==' (or ordering) takes its other operand by '&' lends it:
    // 'a == b' is '&a == &b' for a type that wrote its comparison against '&Self'
    // (the receiver was lent just above). Read-only, where the operand lies; a
    // temporary lasts to the end of its statement. Only the comparison operators
    // ('==', '<', '<=', '>', '>=' and the three-way '<=>'; '!=' is the opposite of '=='),
    // and only after the operands as written found no candidate, so a comparison
    // declared for values or written with its borrows is selected as before.
    if (selected == NULL && status == OverloadNone && (callnode->flags & FlagOperator)
        && (methsym == eqName || methsym == ltName || methsym == leName || methsym == gtName
            || methsym == geName || methsym == threeWayName)
        && callnode->args && callnode->args->used == 1 && isExpNode(nodesGet(callnode->args, 0))) {
        INode **argp = &nodesGet(callnode->args, 0);
        INode *arg = *argp;
        // (a struct: a number has its own comparison, which a borrow cannot cure)
        if (iexpGetTypeDcl(arg)->tag == StructTag) {
            fnCallLendEnumOperand(pstate, argp);
            selected = fnCallBorrowReceiver(pstate, callnode, foundnode, &status, lend);
            if (selected == NULL)
                *argp = arg;
        }
    }

    // 'x[i].m()' where no 'm' takes the element's read-only borrow: the index
    // is in set position, so a type declaring '&[]' lends its mutable borrow
    if (selected == NULL && status == OverloadNone && fnCallIndexAsMut(pstate, callnode)) {
        selected = fnCallFind(lend, foundnode, &callnode->objfn, callnode->args, &status);
        if (selected == NULL && status == OverloadNone)
            selected = fnCallBorrowReceiver(pstate, callnode, foundnode, &status, lend);
    }

    // A call on a reference that does not permit what the method's 'self' borrows
    // is refused as '(*r).m(x)' is, and as a '<-' on it, one entry or several
    // (contentsLowerEntries), is: the method exists and only the permission is
    // wrong, so the call gets the permission's error (ErrorInvType), not the
    // 'no candidate' of a method that is not there. The receiver is read through
    // and borrowed as a value is (fnCallBorrowReceiver), which finds a method only
    // where one by that name takes the arguments, so a call that fails for
    // another reason still reports it. The index '&x[i]' of a read-only receiver
    // keeps its own explanation (fnCallRefIndexWantsMut), which says what to write.
    if (selected == NULL && status == OverloadNone
        && !(methsym == refIndexName && (callnode->flags & FlagIndex))) {
        INode *refobjtype = iexpGetTypeDcl(obj);
        INode *derefobj = obj;
        if (refobjtype->tag == RefTag && !permIsLock(((RefNode*)refobjtype)->perm) && derefInject(&derefobj)) {
            int errsbefore = errors;
            callnode->objfn = derefobj;
            selected = fnCallBorrowReceiver(pstate, callnode, foundnode, &status, lend);
            if (selected == NULL)
                callnode->objfn = obj;
            else if (errors != errsbefore) {
                // The borrow said what the permission refuses (an owner behind a
                // '&'), as the same call on '*r' does: that is the report
                callnode->vtype = errorType;
                return -1;
            }
        }
    }

    if (selected == NULL && status == OverloadNone && !lend && textValueFallback(pstate, callnode))
        return fnCallLowerMethodOn(pstate, callnode, NULL);

    if (selected == NULL) {
        // A text receiver's '<-' that no candidate took (a writer, a String, the
        // console) is the piece's own toText written into the writer the receiver
        // is or lends (textSendFallback)
        if (methsym == lessDashName && (callnode->flags & FlagOpAssgn) && status == OverloadNone
            && !lend && textSendFallback(pstate, callnode, obj)) {
            if (callnode->vtype == errorType)
                return -1;
            return fnCallLowerMethodOn(pstate, callnode, NULL);
        }
        // Nothing takes the call as written: asked again, lending
        if (status == OverloadNone && !lend) {
            lend = 1;
            callnode->objfn = obj;
            goto select;
        }
        // A lock-managed reference reaches its value through a borrow only,
        // which a method's receiver is not made of
        INode *objtype = iexpGetTypeDcl(obj);
        if (objtype->tag == RefTag && permIsLock(((RefNode*)objtype)->perm)) {
            permLockRefused(obj, ((RefNode*)objtype)->perm, "call a method on the value");
        }
        else if (!fnCallRefIndexWantsMut(callnode, foundnode, methsym, status)
            && !fnCallPtrReceiverNotBorrowed(callnode, foundnode, methsym, status)
            && !fnCallBoolOperandWantsNumber(callnode, foundnode, status)
            && !(objdereftype->tag == VectorTag && status == OverloadNone
                && vectorNoCandidate(callnode, objdereftype, methsym)))
            fnCallNoCandidate((INode*)callnode, status, methsym, "method", foundnode, 1);
        // Every path here has reported: the call is a bad value from now on, so
        // what takes it as an argument or an initializer says nothing more of it
        callnode->vtype = errorType;
        return -1;
    }

    // A generic that joined the set, bound only by function signatures, was
    // selected by its arguments' types: its instance for them is what is called,
    // as a generic method named alone is
    if (selected->genericinfo) {
        selected = genericMethodInstance(pstate, callnode, selected, NULL, fnCallExpectFor(callnode));
        if (selected == NULL) {
            callnode->vtype = errorType;
            return -1;
        }
    }

    fnCallPrivateVtable(callnode, (INode*)selected, objdereftype, notpublic);

    if (selected->value && selected->value->tag == IntrinsicTag
        && ((IntrinsicNode*)selected->value)->intrinsicFn == HashNbrIntrinsic) {
        selected = fnCallHashNumber(callnode, selected);
        if (selected == NULL)
            return -1;
    }
    else if (selected->value && selected->value->tag == IntrinsicTag
        && ((IntrinsicNode*)selected->value)->intrinsicFn == TextNbrIntrinsic) {
        selected = fnCallTextNumber(callnode, selected);
        if (selected == NULL)
            return -1;
    }

    // An enum's equality reads its discriminant, which is the whole of the value
    // only where every variant is empty. Where a variant carries fields, the call
    // is the comparison the compiler gave the enum, or a refusal naming the
    // variant that has no '==' of its own for it to call.
    if (selected->value && selected->value->tag == IntrinsicTag
        && ((IntrinsicNode*)selected->value)->intrinsicFn == NoEqIntrinsic) {
        fnCallLowerEnumEq(pstate, callnode, (StructNode*)objdereftype);
        return 1;
    }

    // An enum's method belongs to its variants: each has a clone of it, and the
    // enum's own is never generated. Called through a reference, the tag selects
    // the variant's (fnCallLowerTraitMethod). Called on a value of the enum for a
    // reference receiver ('self: &'), the value was borrowed for it
    // (fnCallBorrowReceiver), so the call is the one through that borrow,
    // '(&k).name()', and is dispatched the same way. Called on a value for a
    // method taking 'self' by value, the tag would have to select it too, and
    // dispatch on a value is not built, so it is refused here rather than left as
    // a call to a function that does not exist. An intrinsic, such as a
    // payload-free enum's '==', is no function and is not refused. On a variant's
    // value the receiver's type is the variant, whose clone is selected. A method
    // whose receiver names the enum ('self: &Lamp') is one function over the
    // whole enum and is called as it is: nothing is read from the tag.
    if (!(callnode->flags & FlagVDisp) && (selected->flags & FlagMethFld)
        && !structIsWholeEnumMethod((INode*)selected)
        && (selected->value == NULL || selected->value->tag != IntrinsicTag)) {
        INode *owner = inodeGetOwner((INode*)selected);
        if (owner != NULL && owner->tag == StructTag && (owner->flags & TraitType)
            && callnode->objfn != obj && iexpGetTypeDcl(callnode->objfn)->tag == RefTag
            && iexpGetTypeDcl(obj)->tag != RefTag
            && fnCallLowerTraitMethod(pstate, callnode, owner))
            return 1;
        // The refusal names the two receivers that do work on a value: a
        // reference, dispatched on the tag, and for an enum one naming it, which
        // is one function over the whole enum
        if (owner != NULL && owner->tag == StructTag && (owner->flags & TraitType)) {
            Name *ownername = ((StructNode*)owner)->namesym;
            if (owner->flags & EnumType)
                errorMsgNode((INode*)callnode, ErrorEnumValueDispatch,
                    "`%s` takes 'self' by value, so each variant runs its own copy, and which variant a value of %s is would have to be read from its tag at run time, which is not built for a value receiver. Match to reach the variant, or declare the receiver 'self: &', which is dispatched on the tag (on a value too), or 'self: %s', one function over the whole enum.",
                    &methsym->namestr, &ownername->namestr, &ownername->namestr);
            else
                errorMsgNode((INode*)callnode, ErrorEnumValueDispatch,
                    "`%s` takes 'self' by value, so each variant runs its own copy, and which variant a value of %s is would have to be read from its tag at run time, which is not built for a value receiver. Match to reach the variant, or declare the receiver 'self: &', which is dispatched on the tag (on a value too).",
                    &methsym->namestr, &ownername->namestr);
            callnode->vtype = errorType;
            return 1;
        }
    }

    // For a method call, make sure object is specified as first argument
    if (callnode->args == NULL) {
        callnode->args = newNodes(1);
    }
    nodesInsert(&callnode->args, callnode->objfn, 0);

    // Re-purpose method's name use node into objfn, so name refers to selected method
    NameUseNode *methodrefnode = (NameUseNode*)callnode->methfld;
    methodrefnode->namesym = selected->namesym;
    methodrefnode->dclnode = (INode*)selected;
    methodrefnode->vtype = selected->vtype;

    callnode->objfn = (INode*)methodrefnode;
    callnode->methfld = NULL;
    callnode->vtype = ((FnSigNode*)selected->vtype)->rettype;

    // Handle copying of value arguments and default arguments
    fnCallFinalizeArgs(pstate, callnode);
    return 1;
}

// We have a reference or pointer, and a method to find (comparison or arithmetic)
// If found, lower the node to a function call (objfn+args)
// Otherwise try again against the type it points to
int fnCallLowerPtrMethod(FnCallNode *callnode, INsTypeNode *methtype) {
    INode *obj = callnode->objfn;
    INode *objtype = iexpGetTypeDcl(obj);
    assert(isNameUseNode(callnode->methfld));
    NameUseNode *methfld = (NameUseNode*)callnode->methfld;
    Name *methsym = methfld->namesym;

    INode *foundnode = iNsTypeFindFnField(methtype, methsym);
    if (!foundnode)
        return 0;

    // For a method call, make sure object is specified as first argument
    if (callnode->args == NULL) {
        callnode->args = newNodes(1);
    }
    nodesInsert(&callnode->args, callnode->objfn, 0);

    enum OverloadMatch status;
    FnDclNode *selected = iNsTypeFindPtrMethod(foundnode, callnode->args, &status);
    if (selected == NULL) {
        fnCallNoCandidate((INode*)callnode, status, methsym, "method", NULL, 0);
        callnode->vtype = ((IExpNode*)obj)->vtype; // make up a vtype
        return 1;
    }

    // Re-purpose method's name use node into objfn, so name refers to selected method
    INode **selfp = &nodesGet(callnode->args, 0);
    INode *selftype = iexpGetTypeDcl(*selfp);
    NameUseNode *methodrefnode = (NameUseNode*)callnode->methfld;
    methodrefnode->namesym = selected->namesym;
    methodrefnode->dclnode = (INode*)selected;
    methodrefnode->vtype = selected->vtype;
    callnode->objfn = (INode*)methodrefnode;
    callnode->methfld = NULL;
    fnCallRefusePtrStep((INode*)callnode, selected, selftype);

    // Now that exactly one candidate is selected, coerce the argument once.
    // These compiler-declared signatures are generic over the pointer/reference's
    // value type, so only a concretely typed parameter takes part in coercion.
    Nodes *parms = ((FnSigNode *)selected->vtype)->parms;
    // '===' and '!==' on two owning references (an 'Rc', a 'Uni', an owning virtual
    // reference) ask which place they name, as the borrows of them would: they
    // neither take nor copy the owner. Handed over as they are, flow analysis moved
    // each owner into the comparison, which drops nothing, so both leaked (Bug 94).
    // Selection above has already required the two to be of one type, so this
    // accepts nothing it did not.
    if ((methsym == sameName || methsym == notSameName) && callnode->args->used == 2) {
        for (int argi = 0; argi < 2; ++argi) {
            INode **argp = &nodesGet(callnode->args, argi);
            INode *argtype = iexpGetTypeDcl(*argp);
            if ((argtype->tag == RefTag || argtype->tag == VirtRefTag)
                && itypeGetTypeDcl(((RefNode*)argtype)->region) != (INode*)borrowRef) {
                // A lock owner may not be lent read-only (ErrorLockAccess: that borrow takes
                // the lock), so it is lent under its own lock permission, which reaches no
                // value and takes no lock: only the pointer is compared
                INode *lentperm = argtype->tag == RefTag && permIsLock(((RefNode*)argtype)->perm)
                    ? ((RefNode*)argtype)->perm : newPermUseNode(roPerm);
                RefNode *lent = newRefNodeFull(argtype->tag, *argp, borrowRef,
                    lentperm, ((RefNode*)argtype)->vtexp);
                if (!iexpCoerce(argp, (INode*)lent))
                    iexpMismatchMsg(*argp, (INode*)lent, ErrorInvType,
                        "'===' and '!==' could not lend this owner to compare it");
            }
        }
    }
    // A '&uni' slice held in a place and taken as the slice a method borrows
    // ('s.len()') is borrowed from, as it is when a user's method takes it
    // (iexpCoerce): handed over as it is, it would be moved, and the second
    // call refused
    if (objtype->tag == ArrayRefTag && parms->used > 0 && iexpGetTypeDcl(nodesGet(parms, 0))->tag == ArrayRefTag) {
        INode *wanted = (INode*)newRefNodeFull(ArrayRefTag, (INode*)callnode, borrowRef,
            newPermUseNode(roPerm), ((RefNode*)objtype)->vtexp);
        if (borrowUniReborrows(*selfp, wanted))
            borrowUniReborrow(selfp, wanted);
    }
    if (parms->used > 1) {
        INode *parm1type = iexpGetTypeDcl(nodesGet(parms, 1));
        if (parm1type->tag != PtrTag && parm1type->tag != RefTag && parm1type->tag != ArrayRefTag
            && !iexpCoerce(&nodesGet(callnode->args, 1), parm1type))
            iexpMismatchMsg(nodesGet(callnode->args, 1), parm1type, ErrorInvType,
                "Expression's type does not match declared parameter");
    }

    callnode->vtype = ((FnSigNode*)selected->vtype)->rettype;
    if (callnode->vtype->tag == PtrTag) {
        INode *t_type = selftype->tag == RefTag? ((RefNode *)selftype)->vtexp : selftype;
        callnode->vtype = t_type;  // Generic substitution for T
    }
    return 1;
}

// The operator an operator application names, or NULL for any other call
static Name *fnCallOperatorName(FnCallNode *node) {
    if (!(node->flags & FlagOperator) || node->methfld == NULL || !isNameUseNode(node->methfld))
        return NULL;
    return ((NameUseNode*)node->methfld)->namesym;
}

// Is this one of the comparisons a reference reads through to its referent for:
// '==', '!=', the four orderings and the three-way '<=>'?
static int fnCallIsValueCompare(Name *op) {
    return op == eqName || op == neName || op == ltName || op == leName || op == gtName || op == geName
        || op == threeWayName;
}

// Does a value of this type have a place that '===' can ask about?
static int fnCallHasPlace(INode *type) {
    return type->tag == RefTag || type->tag == VirtRefTag || type->tag == ArrayRefTag || type->tag == PtrTag;
}

// Type a 'null' operand of a comparison by the other operand: 'p == null' and
// 'null != p' compare with p's raw pointer type, which a pointer's comparison
// requires of both sides (iNsTypeFindPtrMethod). Compared with anything other
// than a raw pointer it is refused. A 'null' receiving any other call has no
// type to take, and is refused too. Answers 0 when the call is now an error.
static int fnCallTypeNullOperands(FnCallNode *node) {
    Name *op = fnCallOperatorName(node);
    int compare = op && (fnCallIsValueCompare(op) || op == sameName || op == notSameName)
        && node->args && node->args->used == 1;
    INode **nullp = NULL;
    if (compare) {
        INode **argp = &nodesGet(node->args, 0);
        if (litIsUntypedNull(*argp) && !litIsUntypedNull(node->objfn))
            litAdoptNullType(nullp = argp, ((IExpNode*)node->objfn)->vtype);
        else if (litIsUntypedNull(node->objfn) && !litIsUntypedNull(*argp))
            litAdoptNullType(nullp = &node->objfn, ((IExpNode*)*argp)->vtype);
    }
    if (litIsUntypedNull(node->objfn))
        litAdoptNullType(nullp = &node->objfn, unknownType);
    if (nullp && inodeIsError(*nullp)) {
        node->vtype = errorType;
        return 0;
    }
    return 1;
}

// Refuse a comparison through a reference whose referent offers none
static void fnCallRefNoCompare(FnCallNode *node, Name *op, char *why) {
    errorMsgNode((INode*)node, ErrorRefNoCompare,
        (op == eqName || op == neName)
            ? "`%s` on references compares the values they refer to, and %s. Use `===` to ask whether two references point to the same place."
            : "`%s` on references compares the values they refer to, and %s. References have no order of their own.",
        &op->namestr, why);
    node->vtype = errorType;
}

static StructNode *fnCallTextOf(INode *objtype);

// Read through one operand of a comparison, positioned on the comparison
static void fnCallDerefOperand(INode **operandp, FnCallNode *node) {
    derefInject(operandp);
    inodeLexCopy(*operandp, (INode*)node);
}

// Why two elements of this type cannot be compared with '==', or NULL when
// they can. It asks what fnCallLowerRefCompare would of the '&a[i] == &b[i]'
// that core's mem.sliceEq compares each pair with, so a refusal is reported
// where the slices are compared rather than inside core: a number, bool or
// pointer compares by its own '==', a reference and a slice by what they
// refer to, and a struct or a payload-free enum by the '==' it declares.
static char *fnCallSliceElemNoEq(INode *elemtype, char *buf, size_t size) {
    INode *type = itypeGetTypeDcl(elemtype);
    switch (type->tag) {
    case PtrTag:
        return NULL;
    case RefTag:
    case ArrayRefTag:
        return fnCallSliceElemNoEq(((RefNode*)type)->vtexp, buf, size);
    case VirtRefTag:
        return "comparing what two virtual references refer to is not built";
    case ArrayTag:
        // (several sizes are nested arrays)
        return fnCallSliceElemNoEq(arrayElemType(type), buf, size);
    default:
        break;
    }
    if (!isMethodType(type))
        return "their element type has no `==`";
    if ((type->flags & TraitType) && !(type->flags & EnumType))
        return "comparing what a reference to a trait refers to is not built";
    INode *found = iNsTypeFindFnField((INsTypeNode*)type, eqName);
    if (found && found->tag == AliasDclTag)
        found = aliasDclResolve(found);
    Name *typename = isNamedNode(type) ? inodeGetName(type) : NULL;
    if (!found || !(found->tag == FnDclTag || found->tag == FnOverloadDclTag) || !(found->flags & FlagMethFld)) {
        if (typename == NULL)
            return "their element type declares no `==`";
        snprintf(buf, size, "%s declares no `==`", &typename->namestr);
        return buf;
    }
    FnDclNode *eqdcl = (FnDclNode*)found;
    if (found->tag == FnDclTag && eqdcl->value && eqdcl->value->tag == IntrinsicTag
        && ((IntrinsicNode*)eqdcl->value)->intrinsicFn == NoEqIntrinsic) {
        // Compared by the comparison the compiler gave it, where it has one
        if (structEnumEqFn((StructNode*)type) != NULL)
            return NULL;
        StructNode *lacking = structEnumVariantWithoutEq((StructNode*)type);
        snprintf(buf, size, "%s is an enum whose variant %s carries fields and declares no `==`",
            typename ? &typename->namestr : "their element type",
            lacking ? &lacking->namesym->namestr : "of them");
        return buf;
    }
    return NULL;
}

// '==' on two slices compares their elements (doc/manual/lib-collections.html,
// "Comparison"): equal when the counts are and each element is '==' to its
// partner. '!=' arrives here as '==' under a '!' (fnCallNeFromEq) unless the
// elements have no '==', which is reported under the '!=' that was written. A
// slice has no order, so an ordering is refused.
//
// The comparison is core's 'mem.sliceEq' (sliceEqFn), a generic function whose
// body is the loop, instantiated at the receiver's element type and called
// with the two slices; the call is then checked as any call is, so the other
// side is converted to that slice as any slice argument is: a slice, a
// reference to an array, an array, or a string literal. A body in Cone rather
// than a lowering of its own gets every element type's '==' -- a number's, a
// pointer's, one a struct declares by value or on references, a nested
// slice's -- from the comparison of references that already selects it.
static void fnCallLowerSliceCompare(TypeCheckState *pstate, FnCallNode *node) {
    Name *op = ((NameUseNode*)node->methfld)->namesym;
    if (op != eqName && op != neName) {
        errorMsgNode((INode*)node, ErrorRefNoCompare,
            "`%s` on two slices is refused: a slice has no order. Compare their elements one by one.",
            &op->namestr);
        node->vtype = errorType;
        return;
    }
    RefNode *slicetype = (RefNode*)iexpGetTypeDcl(node->objfn);
    char buf[256];
    char *why = fnCallSliceElemNoEq(slicetype->vtexp, buf, sizeof(buf));
    if (why) {
        errorMsgNode((INode*)node, ErrorRefNoCompare,
            "`%s` on two slices compares their elements, and %s. Use `===` to ask whether two slices view the same elements.",
            &op->namestr, why);
        node->vtype = errorType;
        return;
    }
    if (op == neName) {
        errorUnreachable((INode*)node, "a slice's '!=' not derived from its '=='");
        node->vtype = errorType;
        return;
    }
    // Found as the core package itself is: a compile without it cannot go on
    FnDclNode *sliceeq = sliceEqFn();
    if (sliceeq == NULL)
        errorExit(ExitNF, "'==' on two slices calls the core package's 'mem.sliceEq', and the core package found declares none.");

    // mem.sliceEq[T], T the receiver's element type
    Nodes *typeargs = newNodes(1);
    nodesAdd(&typeargs, slicetype->vtexp);
    FnDclNode *instance = genericMethodInstance(pstate, node, sliceeq, typeargs, unknownType);
    if (instance == NULL) {
        node->vtype = errorType;
        return;
    }

    // The receiver becomes the first argument, as for any method
    if (node->args == NULL)
        node->args = newNodes(1);
    nodesInsert(&node->args, node->objfn, 0);
    node->objfn = (INode*)newNameUseFromDclNode((INode*)instance, (INode*)node);
    node->methfld = NULL;
    node->vtype = ((FnSigNode*)instance->vtype)->rettype;
    fnCallFinalizeArgs(pstate, node);
}

// '==' on two tuples of the same types, from two to four elements, compares them
// element by element: core's 'mem.tupleEq2' to 'tupleEq4' (tupleEqFn), generic
// functions whose bodies are the comparison '&a.0 == &b.0 && ...', instantiated at
// the element types. As for a slice's comparison the instance is then checked as
// any call is, so an element with no '==' is refused inside it, naming the
// element's type. Both operands are lent read-only where they lie (a value that is
// not a place, to the end of its statement), so nothing is copied or moved in.
// '!=' arrives as '==' under a '!' (fnCallNeFromEq).
static void fnCallLowerTupleCompare(TypeCheckState *pstate, FnCallNode *node) {
    Name *op = ((NameUseNode*)node->methfld)->namesym;
    TupleNode *tuple = (TupleNode*)iexpGetTypeDcl(node->objfn);
    if (op != eqName && op != neName) {
        errorMsgNode((INode*)node, ErrorRefNoCompare,
            "`%s` on two tuples is refused: a tuple has no order. Compare their elements one by one.", &op->namestr);
        node->vtype = errorType;
        return;
    }
    if (op == neName) {
        errorUnreachable((INode*)node, "a tuple's '!=' not derived from its '=='");
        node->vtype = errorType;
        return;
    }
    uint32_t arity = tuple->elems->used;
    FnDclNode *tupleeq = arity >= 2 && arity <= 4 ? tupleEqFn(arity) : NULL;
    if (tupleeq == NULL) {
        errorMsgNode((INode*)node, ErrorRefNoCompare,
            arity >= 2 && arity <= 4
                ? "`==` on two tuples calls the core package's 'mem.tupleEq%d', and the core package found declares none."
                : "`==` compares tuples of two to four elements, and this one has %d. Compare their elements one by one.",
            (int)arity);
        node->vtype = errorType;
        return;
    }
    if (node->args == NULL || node->args->used != 1 || !isExpNode(nodesGet(node->args, 0))
        || !itypeIsSame((INode*)tuple, iexpGetTypeDcl(nodesGet(node->args, 0)))) {
        errorMsgNode((INode*)node, ErrorInvType,
            "A tuple is compared with a tuple of the same element types, and this one is not.");
        node->vtype = errorType;
        return;
    }
    Nodes *typeargs = newNodes(arity);
    INode **elemp;
    uint32_t cnt;
    for (nodesFor(tuple->elems, cnt, elemp))
        nodesAdd(&typeargs, *elemp);
    FnDclNode *instance = genericMethodInstance(pstate, node, tupleeq, typeargs, unknownType);
    if (instance == NULL) {
        node->vtype = errorType;
        return;
    }
    fnCallLendEnumOperand(pstate, &node->objfn);
    fnCallLendEnumOperand(pstate, &nodesGet(node->args, 0));
    nodesInsert(&node->args, node->objfn, 0);
    node->objfn = (INode*)newNameUseFromDclNode((INode*)instance, (INode*)node);
    node->methfld = NULL;
    node->vtype = ((FnSigNode*)instance->vtype)->rettype;
    fnCallFinalizeArgs(pstate, node);
}

// '.hash(h)' on a fixed array whose elements are Hash, through any depth of arrays:
// core's 'mem.arrayHash' (arrayHashFn), instantiated at the array type and that
// element. Answers 0, changing nothing, where this is not such a call.
static int fnCallLowerArrayHash(TypeCheckState *pstate, FnCallNode *node) {
    if (node->methfld == NULL || !isNameUseNode(node->methfld)
        || ((NameUseNode*)node->methfld)->namesym != hashName
        || node->args == NULL || node->args->used != 1 || arrayHashTrait() == NULL)
        return 0;
    INode *arraytype = iexpGetTypeDcl(node->objfn);
    if (arraytype->tag == RefTag) {
        // Nothing is reached through a key: the dispatch refuses it
        if (lifeIsKey(arraytype))
            return 0;
        arraytype = itypeGetTypeDcl(((RefNode*)arraytype)->vtexp);
    }
    if (arraytype->tag != ArrayTag)
        return 0;
    INode *elemtype = arrayElemType(arraytype);
    while (itypeGetTypeDcl(elemtype)->tag == ArrayTag)
        elemtype = arrayElemType(itypeGetTypeDcl(elemtype));
    if (!genericTypeIs(elemtype, arrayHashTrait()))
        return 0;
    Nodes *typeargs = newNodes(2);
    nodesAdd(&typeargs, arraytype);
    nodesAdd(&typeargs, elemtype);
    FnDclNode *instance = genericMethodInstance(pstate, node, arrayHashFn(), typeargs, unknownType);
    if (instance == NULL) {
        node->vtype = errorType;
        return 1;
    }
    fnCallLendEnumOperand(pstate, &node->objfn);
    nodesInsert(&node->args, node->objfn, 0);
    node->objfn = (INode*)newNameUseFromDclNode((INode*)instance, (INode*)node);
    node->methfld = NULL;
    node->vtype = ((FnSigNode*)instance->vtype)->rettype;
    fnCallFinalizeArgs(pstate, node);
    return 1;
}

// An array literal compared with an array of another type takes that array's
// element type, as it does where that type is declared ('let b: Array[i64, 2] =
// [1, 2]'), when it holds only literals with no type of their own and the other
// side is not such a literal too: two of those keep their defaults, as two
// number literals beside an operator do. Where it cannot take the type, nothing
// changes, and the comparison refuses the two types.
static void fnCallAdoptArrayLit(INode **litp, INode *other) {
    INode *othertype = iexpGetTypeDcl(other);
    if (arrayLitIsUntyped(*litp, othertype) && !arrayLitIsUntyped(other, NULL))
        arrayLitCoerce((ArrayNode*)*litp, othertype);
}

// '==' on two arrays of the same type compares their elements, as two slices'
// are: each is lent read-only where it lies (a value that is not a place, to the
// end of its statement), taken as a slice of all its elements, and compared by
// fnCallLowerSliceCompare. '!=' arrives as '==' under a '!' (fnCallNeFromEq)
// unless the elements have no '=='. An array has no order, as a slice has none.
// The length is part of the type, so arrays of different lengths do not compare.
static void fnCallLowerArrayCompare(TypeCheckState *pstate, FnCallNode *node) {
    Name *op = ((NameUseNode*)node->methfld)->namesym;
    if (op != eqName && op != neName) {
        errorMsgNode((INode*)node, ErrorRefNoCompare,
            "`%s` on two arrays is refused: an array has no order. Compare their elements one by one.",
            &op->namestr);
        node->vtype = errorType;
        return;
    }
    INode **argp = &nodesGet(node->args, 0);
    if (!itypeIsSame(iexpGetTypeDcl(node->objfn), iexpGetTypeDcl(*argp))) {
        fnCallAdoptArrayLit(&node->objfn, *argp);
        fnCallAdoptArrayLit(argp, node->objfn);
    }
    INode *arraytype = iexpGetTypeDcl(node->objfn);
    if (!itypeIsSame(arraytype, iexpGetTypeDcl(*argp))) {
        errorMsgNode((INode*)node, ErrorInvType,
            "An array is compared with an array of the same element type and length, and this one is not.");
        node->vtype = errorType;
        return;
    }
    char buf[256];
    char *why = fnCallSliceElemNoEq(arrayElemType(arraytype), buf, sizeof(buf));
    if (why) {
        errorMsgNode((INode*)node, ErrorRefNoCompare,
            "`%s` on two arrays compares their elements, and %s.", &op->namestr, why);
        node->vtype = errorType;
        return;
    }
    INode *slicetype = (INode*)newRefNodeFull(ArrayRefTag, (INode*)node, borrowRef,
        newPermUseNode(roPerm), arrayElemType(arraytype));
    fnCallLendEnumOperand(pstate, &node->objfn);
    fnCallLendEnumOperand(pstate, argp);
    if (!iexpCoerce(&node->objfn, slicetype)) {
        errorUnreachable((INode*)node, "a borrowed array that is no slice of its elements");
        node->vtype = errorType;
        return;
    }
    fnCallLowerSliceCompare(pstate, node);
}

// An array, a reference to one, or a '&str' (a string literal is one), compared
// with a slice is taken as the slice it converts to, as the other side of a slice's comparison already is:
// '"box" == s' means what 's == "box"' does. Answers 0, changing nothing,
// where the other side is not a slice.
static int fnCallArrayAsSlice(TypeCheckState *pstate, FnCallNode *node) {
    if (node->args == NULL || node->args->used != 1)
        return 0;
    INode *argtype = iexpGetTypeDcl(nodesGet(node->args, 0));
    if (argtype->tag != ArrayRefTag)
        return 0;
    INode *slicetype = (INode*)newRefNodeFull(ArrayRefTag, (INode*)node, borrowRef,
        newPermUseNode(roPerm), ((RefNode*)argtype)->vtexp);
    if (!iexpCoerce(&node->objfn, slicetype)) {
        errorMsgNode(node->objfn, ErrorInvType,
            "An array compared with a slice is compared as a slice of the same element type, and this one's elements differ.");
        node->vtype = errorType;
        return 1;
    }
    fnCallLowerSliceCompare(pstate, node);
    return 1;
}

// '==', '!=' or an ordering written on a reference compares what it refers to.
// A reference reads as its value everywhere else -- 'r.x', 'r.method()' -- so a
// comparison does too; '===' is what asks whether two references are the same
// place, and refType declares only that. A raw pointer is the exception, whose
// operators are on the pointer (the retry in fnCallLowerMethod says why).
//
// A reference compared with a value is read through only where it is a borrow of
// a value that copies freely (fnCallBorrowReadsThrough), as an operator reads any
// such borrow through. Any other is refused rather than read through on one
// side only, so 'r == v' never says something '*r == v' does not.
//
// A referent type that declares the operator for references ('self: &', 'other &T')
// takes the operands as they are. Otherwise both are dereferenced and the value's
// operator selected, exactly as for '*a == *b'. A reference to a pointer, to
// another reference or to a slice reads through to that, which then compares as
// it would by value.
static void fnCallLowerRefCompare(TypeCheckState *pstate, FnCallNode *node) {
    Name *op = ((NameUseNode*)node->methfld)->namesym;
    RefNode *reftype = (RefNode*)iexpGetTypeDcl(node->objfn);
    INode **argp = &nodesGet(node->args, 0);
    if (iexpGetTypeDcl(*argp)->tag != RefTag) {
        // A reference to an array, or to 'str' (a literal is one), is taken as a slice
        if ((itypeGetTypeDcl(reftype->vtexp)->tag == ArrayTag || refIsFat(reftype))
            && fnCallArrayAsSlice(pstate, node))
            return;
        // A borrow of a value that copies freely is read through against a value
        // too: 'x > 1', 'x == y' with 'y' a plain value. Any other referent is
        // refused rather than read through on one side only.
        if (!fnCallBorrowReadsThrough(node->objfn)) {
            errorMsgNode((INode*)node, ErrorRefCompareMixed,
                "`%s` on a reference compares the value it refers to, so the other side must be a reference too. Dereference the reference (`*r`) to compare it with a value.",
                &op->namestr);
            node->vtype = errorType;
            return;
        }
    }

    INode *referent = itypeGetTypeDcl(reftype->vtexp);

    // References to two arrays compare the arrays (fnCallLowerArrayCompare)
    if (referent->tag == ArrayTag && iexpGetTypeDcl(*argp)->tag == RefTag
        && itypeGetTypeDcl(((RefNode*)iexpGetTypeDcl(*argp))->vtexp)->tag == ArrayTag) {
        fnCallDerefOperand(&node->objfn, node);
        fnCallDerefOperand(argp, node);
        fnCallLowerArrayCompare(pstate, node);
        return;
    }

    // Text through an owner, '&Uni[str]' or '&Rc[str]', against text one level
    // shallower, '&str': only the owner's side is read through, as '&str ==
    // &Uni[str]' already reads through the owner when it takes its other side, so
    // the comparison does not depend on operand order
    if (referent->tag == RefTag && iexpGetTypeDcl(*argp)->tag == RefTag) {
        INode *otherreferent = itypeGetTypeDcl(((RefNode*)iexpGetTypeDcl(*argp))->vtexp);
        if (otherreferent->tag != RefTag && otherreferent->tag != PtrTag && otherreferent->tag != ArrayRefTag
            && fnCallTextOf(iexpGetTypeDcl(node->objfn)) != NULL && fnCallTextOf(iexpGetTypeDcl(*argp)) != NULL) {
            fnCallDerefOperand(&node->objfn, node);
            fnCallLowerRefCompare(pstate, node);
            return;
        }
    }
    if (referent->tag == PtrTag || referent->tag == RefTag || referent->tag == ArrayRefTag) {
        fnCallDerefOperand(&node->objfn, node);
        // The other side is a value where a borrow of a borrow was read through
        // against it (fnCallBorrowReadsThrough): nothing there to read
        if (iexpGetTypeDcl(*argp)->tag == RefTag)
            fnCallDerefOperand(argp, node);
        if (referent->tag == RefTag)
            fnCallLowerRefCompare(pstate, node);
        else if (referent->tag == ArrayRefTag)
            fnCallLowerSliceCompare(pstate, node);
        else
            fnCallLowerPtrMethod(node, ptrType);
        return;
    }
    // An enum against an empty variant of it asks the tag alone, whoever wrote its '=='
    if (op == eqName && referent->tag == StructTag && (referent->flags & EnumType)
        && fnCallLowerEnumTagTest(pstate, node, (StructNode*)referent))
        return;
    // Tuples are compared as the values they refer to (fnCallLowerTupleCompare)
    if (referent->tag == TTupleTag) {
        fnCallDerefOperand(&node->objfn, node);
        if (iexpGetTypeDcl(*argp)->tag == RefTag)
            fnCallDerefOperand(argp, node);
        fnCallLowerTupleCompare(pstate, node);
        return;
    }
    if (!isMethodType(referent)) {
        fnCallRefNoCompare(node, op, "the type they refer to has no comparison");
        return;
    }
    // A trait's method is dispatched on the variant, and neither dispatch nor a
    // load of a trait's value is what a comparison can build here. An enum is
    // flagged a trait too, but is a value of one size with its own '=='.
    if ((referent->flags & TraitType) && !(referent->flags & EnumType)) {
        fnCallRefNoCompare(node, op, "comparing what a reference to a trait refers to is not built");
        return;
    }
    INode *found = iNsTypeFindFnField((INsTypeNode*)referent, op);
    if (found && found->tag == AliasDclTag)
        found = aliasDclResolve(found);
    if (!found || !(found->tag == FnDclTag || found->tag == FnOverloadDclTag) || !(found->flags & FlagMethFld)) {
        fnCallRefNoCompare(node, op, "the type they refer to declares no such operator");
        return;
    }

    // A candidate declared for references matches the operands as written; only
    // when none does are both read through. Selection itself, and any ambiguity,
    // is fnCallLowerMethod's.
    fnCallDemandCandidates(found);
    enum OverloadMatch status;
    if (iNsTypeFindMethod(found, &node->objfn, node->args, &status) == NULL && status == OverloadNone) {
        fnCallDerefOperand(&node->objfn, node);
        if (iexpGetTypeDcl(*argp)->tag == RefTag)
            fnCallDerefOperand(argp, node);
    }
    fnCallLowerMethod(pstate, node);
}

// An owner of 'Array[T]' indexed, 'o[i]', '&o[a..<b]' or '&o[i]', is indexed as
// the slice it lends: the receiver is coerced to '&Array[T]' (the slice, read
// only unless the borrow written is writable, or an element is assigned), and
// the index goes on as a slice's. A range borrowed has the borrow the parser
// put round the receiver dropped, as for text (fnCallLowerStrRange). Answers 1
// when the receiver was replaced, 0 when the index is not of an owner of the
// body, and -1 when the owner cannot be lent as the index needs (reported).
static int fnCallBodyAsSlice(TypeCheckState *pstate, FnCallNode *node) {
    if (!(node->flags & FlagIndex) || node->methfld != NULL || (node->flags & FlagLvalOp))
        return 0;
    INode *recv = node->objfn;
    // Read only, unless an element is assigned through the owner, or borrowed
    // writable as written
    INode *perm = (INode*)(fnCallIsSetIndex(node) ? mutPerm : roPerm);
    if ((node->flags & FlagBorrow) && recv->tag == BorrowTag && (recv->flags & FlagSuffix)) {
        perm = ((RefNode*)recv)->perm;
        INode *inner = ((RefNode*)recv)->vtexp;
        if (inner->tag == DerefTag)
            inner = ((StarNode*)inner)->vtexp;
        if (!isExpNode(inner))
            return 0;
        INode *held = iexpGetTypeDcl(inner);
        while (held->tag == RefTag && itypeGetTypeDcl(((RefNode*)held)->vtexp)->tag == RefTag) {
            derefInject(&inner);
            held = iexpGetTypeDcl(inner);
        }
        if (held->tag != RefTag || !itypeIsArrayBody(((RefNode*)held)->vtexp))
            return 0;
        recv = varDclTempValue(pstate, inner);
    }
    else {
        INode *held = iexpGetTypeDcl(recv);
        while (held->tag == RefTag && itypeGetTypeDcl(((RefNode*)held)->vtexp)->tag == RefTag) {
            derefInject(&recv);
            held = iexpGetTypeDcl(recv);
        }
        if (held->tag != RefTag || !itypeIsArrayBody(((RefNode*)held)->vtexp))
            return 0;
    }
    INode *held = iexpGetTypeDcl(recv);
    INode *slicetype = (INode*)newRefNodeFull(ArrayRefTag, (INode*)node, borrowRef, perm,
        itypeLenBodyElem(((RefNode*)held)->vtexp));
    if (!itypeTypeCheck(pstate, &slicetype))
        return -1;
    if (!iexpCoerce(&recv, slicetype)) {
        if (perm == (INode*)roPerm)
            errorMsgNode((INode*)node, ErrorBadIndex, "This owner of an Array cannot be lent as a slice to read it through.");
        else
            errorMsgNode((INode*)node, ErrorNoMut,
                "The elements of this owner of an Array cannot be changed through it: its permission does not allow a writable borrow.");
        return -1;
    }
    node->objfn = recv;
    return 1;
}

// The text a receiver reaches, through any references: 'str' itself, or a type
// that lends it (structLentBody). NULL for anything else.
static StructNode *fnCallTextOf(INode *objtype) {
    for (;;) {
        if (objtype->tag == RefTag)
            objtype = itypeGetTypeDcl(((RefNode*)objtype)->vtexp);
        else
            break;
    }
    if (objtype == (INode*)strTypeDcl)
        return strTypeDcl;
    if (objtype->tag == StructTag && structLentBody((StructNode*)objtype) == strTypeDcl)
        return (StructNode*)objtype;
    return NULL;
}

// A range borrowed from text, '&s[a..<b]', '&s[a..]' or '&s[a..=b]', is a call
// of the text's 'slice', 'sliceFrom' or 'sliceThrough' on what is being
// indexed: the method checks the bounds fall between characters and gives a
// '&str' that keeps the text borrowed, as any method's borrow does. Answers 0,
// changing nothing, where the receiver is not text.
//
// The receiver is the borrow the parser put around it, already checked
// (borrowReassocIndex). That borrow is dropped: the method borrows its receiver
// itself, as 'x.slice(a, b)' written out would. What it borrowed is the place
// itself, or, where the place is reached through a reference, the reference
// ('s' for a '&str' s: the borrow dereferenced it); a temporary the borrow
// hid in a local of the statement (the 's.view()' of '&s.view()[1..]') is taken
// as the expression it was, the local never declared.
static int fnCallLowerStrRange(TypeCheckState *pstate, FnCallNode *node) {
    if ((node->flags & (FlagIndex | FlagRange | FlagBorrow)) != (FlagIndex | FlagRange | FlagBorrow)
        || node->methfld != NULL || node->objfn == NULL || node->objfn->tag != BorrowTag)
        return 0;
    RefNode *borrow = (RefNode*)node->objfn;
    if (!(borrow->flags & FlagSuffix) || fnCallTextOf(iexpGetTypeDcl(borrow->vtexp)) == NULL)
        return 0;
    INode *recv = borrow->vtexp;
    if (recv->tag == DerefTag)
        recv = ((StarNode*)recv)->vtexp;
    node->objfn = varDclTempValue(pstate, recv);
    // A reference to a reference to text is read through to the reference to it
    for (;;) {
        INode *rtype = iexpGetTypeDcl(node->objfn);
        if (rtype->tag != RefTag || itypeGetTypeDcl(((RefNode*)rtype)->vtexp)->tag != RefTag)
            break;
        derefInject(&node->objfn);
    }
    Name *meth = node->args->used == 1 ? nametblFind("sliceFrom", 9)
        : (node->flags & FlagRangeIncl) ? nametblFind("sliceThrough", 12) : nametblFind("slice", 5);
    node->methfld = (INode*)newMemberUseNode(meth);
    node->flags &= ~(FlagIndex | FlagBorrow | FlagRange | FlagRangeIncl);
    if (fnCallLowerMethod(pstate, node) == 0) {
        errorMsgNode((INode*)node, ErrorNoMeth, "No method named %s found that matches the range.", &meth->namestr);
        node->vtype = errorType;
    }
    return 1;
}

// '==', '!=' and the orderings between two kinds of text -- 'str' through any
// reference or owner, and a type that lends one -- compare the bytes, as Rust's
// cross-type PartialEq does: a lending operand (a String) is replaced by the
// borrow it lends, 'a.view()', so the comparison is between two texts, whether
// the operands are values or references.
static void fnCallLentOperands(TypeCheckState *pstate, FnCallNode *node) {
    Name *op = fnCallOperatorName(node);
    if (op == NULL || !fnCallIsValueCompare(op) || node->args == NULL || node->args->used != 1)
        return;
    INode **argp = &nodesGet(node->args, 0);
    if (!isExpNode(node->objfn) || !isExpNode(*argp))
        return;
    StructNode *left = fnCallTextOf(iexpGetTypeDcl(node->objfn));
    StructNode *right = fnCallTextOf(iexpGetTypeDcl(*argp));
    if (left == NULL || right == NULL || (left == strTypeDcl && right == strTypeDcl))
        return;
    if (left != strTypeDcl)
        structLendView(pstate, left, &node->objfn, (INode*)node);
    if (right != strTypeDcl)
        structLendView(pstate, right, argp, (INode*)node);
}

// The receiver is a plain reference to a trait (or union) and the name it calls
// is a method rather than a field. Return 0 when this is not that case.
//
// Such a call dispatches on which variant the reference points at, which the
// trait's own declaration cannot answer: an abstract method has no body, and a
// method with a body is a default that was cloned into each variant, so neither
// the requirement nor the original is a function anything can call. Reaching one
// is what left the call naming a declaration with no symbol, and generation
// dereferenced that null.
//
// The route is the one doc/manual/mod-substitution.html#traitvar describes -- the tag says which
// variant, that selects the vtable, and the vtable holds the method -- and it is
// already built as the coercion from '&Trait' to '&<Trait'. So this coerces and
// then dispatches virtually, which is what a caller otherwise has to write by
// hand. An open trait has no tag and refvirtMatches refuses the coercion, which
// is the same page's rule; that refusal is reported here rather than left to a
// crash.
int fnCallLowerTraitMethod(TypeCheckState *pstate, FnCallNode *callnode, INode *objdereftype) {
    if (objdereftype->tag != StructTag || !(objdereftype->flags & TraitType))
        return 0;
    if (callnode->methfld == NULL || !isNameUseNode(callnode->methfld))
        return 0;

    // A field is reached through the trait's own layout and needs no dispatch,
    // which is what fnCallLowerMethod already does with it
    Name *methsym = ((NameUseNode*)callnode->methfld)->namesym;
    INode *foundnode = iNsTypeFindFnField((INsTypeNode*)objdereftype, methsym);
    if (foundnode == NULL || foundnode->tag == FieldDclTag)
        return 0;
    // A method over the whole enum is called on the reference as it is
    if (structIsWholeEnumMethod(foundnode))
        return 0;

    RefNode *objtype = (RefNode*)iexpGetTypeDcl(callnode->objfn);
    if (objtype->tag != RefTag)
        return 0;

    // A '&uni' held where others reach it, through references that write, is
    // given to the method as no more than 'self' declares: refused where that is
    // '&uni' or '&imm', else borrowed '&mut' for the dispatch. (Through one that
    // only reads, the conversion below is refused already.)
    if (borrowUniSharedPlace(callnode->objfn, (INode*)uniPerm) && iexpReachWrites(callnode->objfn)) {
        INode *method = foundnode->tag == AliasDclTag ? aliasDclResolve(foundnode) : foundnode;
        if (method->tag == FnDclTag) {
            FnSigNode *sig = (FnSigNode*)((FnDclNode*)method)->vtype;
            INode *selftype = sig->parms->used > 0 ? itypeGetTypeDcl(((IExpNode*)nodesGet(sig->parms, 0))->vtype) : NULL;
            if (selftype && selftype->tag == RefTag
                && borrowUniSharedRefused(callnode->objfn, ((RefNode*)selftype)->perm)) {
                callnode->vtype = errorType;
                return 1;
            }
        }
        borrowUniHeldLook(&callnode->objfn);
        objtype = (RefNode*)iexpGetTypeDcl(callnode->objfn);
    }

    // Build '&<perm Trait' and let coercion decide whether it is reachable
    RefNode *vreftype = newRefNodeFull(VirtRefTag, (INode*)callnode, (INode*)borrowRef,
                                       objtype->perm, objtype->vtexp);
    INode *vreftypep = (INode*)vreftype;
    if (itypeTypeCheck(pstate, &vreftypep) == 0)
        return 1;   // already reported

    if (!iexpCoerce(&callnode->objfn, vreftypep)) {
        errorMsgNode((INode*)callnode, ErrorNoMeth,
            "`%s` is dispatched on the variant, which a reference to an open trait cannot determine. Use a virtual reference (&<).",
            &methsym->namestr);
        callnode->vtype = errorType;
        return 1;
    }

    callnode->flags |= FlagVDisp;
    fnCallLowerMethod(pstate, callnode);
    return 1;
}

// objfn names an overload set. Select the one candidate that accepts the call's
// arguments, rewrite the call to that concrete function, then finalize its arguments.
int fnCallLowerOverloadFn(TypeCheckState *pstate, FnCallNode **nodep) {
    FnCallNode *node = *nodep;
    NameUseNode *fnuse = (NameUseNode*)node->objfn;
    // Through the alias where a fold is what bound the name here. The visibility
    // already checked was the alias's own, and the overload set is its target's
    FnOverloadDclNode *overloadnode = (FnOverloadDclNode*)nameUseGetDcl(fnuse);

    if ((node->flags & FlagIndex) || node->methfld != NULL) {
        errorMsgNode((INode*)node->objfn, ErrorNoMeth, "A function may not be called using indexing or a method.");
        return 1;
    }

    // A generic type's own overload name, reached from outside it, names
    // candidates that only its instances have
    if (nameUseTemplateMember(fnuse, nodesGet(overloadnode->overloads, 0))) {
        node->vtype = errorType;
        return 1;
    }

    // Test every candidate the overload name declares, without altering the call,
    // each analyzed first (Rule 1), as a function named alone is by its name use
    fnCallDemandCandidates((INode*)overloadnode);
    enum OverloadMatch status;
    shapeRefusedClear();
    FnDclNode *selected = iNsTypeFindMethod((INode*)overloadnode, NULL, node->args, &status);
    // Only a call no candidate takes is asked again with lending
    if (selected == NULL && status == OverloadNone) {
        borrowLendSelecting(1);
        selected = iNsTypeFindMethod((INode*)overloadnode, NULL, node->args, &status);
        borrowLendSelecting(0);
    }
    if (selected == NULL) {
        fnCallNoCandidate((INode*)node, status, overloadnode->namesym, "function", (INode*)overloadnode, 0);
        node->vtype = errorType;
        return 1;
    }

    // Rewrite the callee to the selected concrete declaration, so nothing downstream
    // ever sees the overload node, then insert coercions and defaults exactly once
    fnuse->namesym = selected->namesym;
    fnuse->dclnode = (INode*)selected;
    fnuse->vtype = selected->vtype;
    // A generic is called as one named directly is: its type arguments are
    // inferred from the arguments, which are all checked, and the instance
    // becomes the callee (genericSubstitute)
    if (selected->genericinfo)
        return genericSubstitute(pstate, nodep, fnCallExpectFor(node));
    fnCallFinalizeArgs(pstate, node);
    return 1;
}

// Is 'place' a local variable or parameter that may be given a new value, named
// as it is declared: what 'x = x + y' may move out of and then store into, as no
// field, element, reference's referent or global may be
static int fnCallIsWritableLocal(INode *place) {
    if (!isNameUseNode(place) || !isExpNode(place))
        return 0;
    VarDclNode *var = (VarDclNode*)((NameUseNode*)place)->dclnode;
    return var && var->tag == VarDclTag && var->scope > 0 && !(var->flags & FlagStatic)
        && (permGetFlags(var->perm) & MayWrite) && iexpGetTypeDcl(place)->tag != RefTag
        && itypeIsSame(((IExpNode*)place)->vtype, var->vtype);
}

// Lower opassign method for method-based types
void fnCallOpAssgn(TypeCheckState *pstate, FnCallNode **nodep) {
    FnCallNode *callnode = *nodep;
    INode *place = callnode->objfn;
    INode *objtype = iexpGetTypeDcl(callnode->objfn);
    assert(isNameUseNode(callnode->methfld));
    NameUseNode *methfld = (NameUseNode*)callnode->methfld;
    Name *methsym = methfld->namesym;

    // Change first argument to &mut obj, unless the receiver already is a
    // reference, which is taken as it is. Either way the rest of this works on
    // a reference to the method-declaring type: the operator is looked up on
    // that type, and the rewrite below dereferences the reference to reach it.
    // A '<-' on a value is the exception: it borrows its receiver with what
    // the method it selects declares for 'self' (fnCallBorrowReceiver, as a
    // named method does), because the selection depends on the entry appended.
    if (objtype->tag == RefTag)
        objtype = itypeGetTypeDcl(((RefNode *)objtype)->vtexp);
    else if (methsym != lessDashName)
        borrowMutRef(&callnode->objfn, objtype, newPermUseNode(mutPerm));

    // Lower to op-assign, if method supported by type
    if (iNsTypeFindFnField((INsTypeNode*)objtype, methsym)) {
        fnCallLowerMethod(pstate, callnode);
        return;
    }

    // '<-' has no base operator to rewrite to, so a type that does not declare
    // it is missing it, and is reported as any other missing operator method is
    Name *basesym = fnCallOpEqMethod(methsym);
    if (basesym == NULL) {
        errorMsgNode((INode*)callnode, ErrorNoMbr, "Method or field `%s` not found.", &methsym->namestr);
        callnode->vtype = errorType;
        return;
    }

    // A receiver that is a reference which moves, written so or left by
    // borrowing '*x', is lent, not moved into 'tmp'
    borrowOpAssgnReferent(&callnode->objfn);

    // An operand holding an 'await', 'x += await f()', is made first, into a
    // local of the rewrite: the seam comes before the place is borrowed, so the
    // rest of the statement -- borrowing the place, reading it, storing the
    // sum -- runs after the seam, where the place is reached again (await.h,
    // awaitIsPath). Made after the borrow, the operand's seam would end it
    VarDclNode *operand = NULL;
    if (callnode->args && callnode->args->used == 1 && awaitWithin(nodesGet(callnode->args, 0))) {
        INode *exp = nodesGet(callnode->args, 0);
        operand = newVarDclFull(tempLocalName, VarDclTag, ((IExpNode*)exp)->vtype, (INode*)immPerm, exp);
        inodeLexCopy((INode*)operand, exp);
        NameUseNode *opname = newNameUseNode(tempLocalName);
        opname->vtype = operand->vtype;
        opname->dclnode = (INode *)operand;
        inodeLexCopy((INode*)opname, exp);
        nodesGet(callnode->args, 0) = (INode *)opname;
    }

    // Let's try rewriting to: {let tmp = lval; *tmp = *tmp + expr}
    VarDclNode *tmpvar = newVarDclFull(tempName, VarDclTag, ((IExpNode*)callnode->objfn)->vtype, (INode*)immPerm, callnode->objfn);
    inodeLexCopy((INode*)tmpvar, (INode*)callnode);
    NameUseNode *tmpname = newNameUseNode(tempName);
    tmpname->vtype = tmpvar->vtype;
    tmpname->dclnode = (INode *)tmpvar;
    inodeLexCopy((INode*)tmpname, (INode*)callnode);
    INode *derefvar = (INode *)tmpname;
    derefInject(&derefvar);
    // Where the place is '*p' through a raw pointer, the borrow above left the
    // pointer, and these dereferences are the ones the place wrote: they take
    // its position, so that a 'trust' on the place covers them (trustCovers)
    INode *derefat = (INode*)callnode;
    if (place->tag == DerefTag && iexpGetTypeDcl(((StarNode*)place)->vtexp)->tag == PtrTag)
        derefat = place;
    inodeLexCopy(derefvar, derefat);
    callnode->objfn = derefvar;
    methfld->namesym = basesym;
    if (fnCallLowerMethod(pstate, callnode) == 0) {
        errorMsgNode((INode*)callnode, ErrorNoMeth,
            "No method/field named %s found that matches the call's arguments.",
            &methsym->namestr);
        return;
    }
    INode *dereflval = (INode *)tmpname;
    derefInject(&dereflval);
    inodeLexCopy(dereflval, derefat);
    // The result is stored back, so it must be what the place holds
    INode *sum = (INode*)callnode;
    if (callnode->vtype != errorType && !iexpCoerce(&sum, ((IExpNode*)dereflval)->vtype)) {
        errorMsgNode((INode*)callnode, ErrorInvType,
            "`%s` stores what %s's method `%s` gives back into the place it changes, and `%s` gives %s, not the place's %s.",
            &methsym->namestr, itypeName(objtype), &basesym->namestr, &basesym->namestr,
            itypeName(callnode->vtype), itypeName(((IExpNode*)dereflval)->vtype));
        *((INode**)nodep) = newErrorNode((INode*)callnode);
        return;
    }
    // A '+' that takes 'self' by value consumes what the place holds. A local
    // may be consumed and then given the result, so it is written as
    // 'x = x + y'; no other place may, and keeps 'tmp', through which the value
    // cannot move out
    INode *target = dereflval;
    int byvalue = callnode->args && callnode->args->used > 0 && nodesGet(callnode->args, 0) == derefvar
        && iexpIsMove(derefvar) && fnCallIsWritableLocal(place);
    if (byvalue) {
        NameUseNode *self = newNameUseNode(((NameUseNode*)place)->namesym);
        *self = *(NameUseNode*)place;
        nodesGet(callnode->args, 0) = (INode*)self;
        NameUseNode *stored = newNameUseNode(((NameUseNode*)place)->namesym);
        *stored = *(NameUseNode*)place;
        target = (INode*)stored;
        VarDclNode *var = (VarDclNode*)stored->dclnode;
        if (var->nwrites < 255)
            ++var->nwrites;
        narrowAssigned(target, sum);
    }
    AssignNode *tmpassgn = newAssignNode(NormalAssign, target, sum);
    inodeLexCopy((INode*)tmpassgn, (INode*)callnode);
    tmpassgn->vtype = ((IExpNode*)sum)->vtype;
    BlockNode *blk = newBlockNode();
    inodeLexCopy((INode*)blk, (INode*)callnode);
    blk->vtype = ((IExpNode*)sum)->vtype;
    blk->flags |= FlagKeepTemps | FlagOpAssgnBlk;
    if (operand)
        nodesAdd(&blk->stmts, (INode*)operand);
    if (!byvalue)
        nodesAdd(&blk->stmts, (INode*)tmpvar);
    nodesAdd(&blk->stmts, (INode*)tmpassgn);
    *((INode**)nodep) = (INode*)blk;
}

// A type that declares '==' and no '!=' has its '!=' derived, as 'not (a == b)'
// (doc/manual/rec-methods.html#compare, "Comparison Operator Methods"). Asked of a struct
// receiver's own type, or of the struct a reference refers to, through any
// number of references, since '!=' on references compares the values
// (fnCallLowerRefCompare). A type that declares its own '!=' keeps it, an
// enum's intrinsic pair is declared together, a number declares both, and a
// type declaring neither is left to be reported missing its '!='. A slice's
// '!=', directly or through references, is derived the same way, since its
// '==' is the only comparison of elements (fnCallLowerSliceCompare), where
// the elements have a '==' to compare with; so is that of an array, or a
// reference to one, compared with a slice (fnCallArrayAsSlice). A pointer
// declares its own '!=', which is on the pointer and never asks the referent;
// a virtual reference refuses '!=' on what it refers to, and '!==', identity,
// is never derived.
static int fnCallNeFromEq(FnCallNode *node, INode *objtype) {
    if (!(node->flags & FlagOperator) || node->methfld == NULL || !isNameUseNode(node->methfld)
        || ((NameUseNode*)node->methfld)->namesym != neName)
        return 0;
    INode *argtype = node->args && node->args->used > 0 ? iexpGetTypeDcl(nodesGet(node->args, 0)) : NULL;
    INode *held = objtype->tag == RefTag ? itypeGetTypeDcl(((RefNode*)objtype)->vtexp) : objtype;
    if (held->tag == ArrayTag && argtype && argtype->tag == ArrayRefTag)
        objtype = argtype;
    // Text against a slice of bytes is compared as the slice it converts to
    // (fnCallArrayAsSlice), which '!=' derives from '==' as for two slices
    if (objtype->tag == RefTag && argtype && argtype->tag == ArrayRefTag
        && itypeGetTypeDcl(((RefNode*)objtype)->vtexp) == (INode*)strTypeDcl)
        return 1;
    // A reference against a value is refused under the '!=' that was written,
    // not under a derived '==', unless it is a borrow that is read through
    // against a value (fnCallBorrowTypeReadsThrough)
    if (objtype->tag == RefTag && argtype && argtype->tag != RefTag && !fnCallBorrowTypeReadsThrough(objtype))
        return 0;
    while (objtype->tag == RefTag)
        objtype = itypeGetTypeDcl(((RefNode*)objtype)->vtexp);
    // two arrays', from the '==' that compares their elements, where they have
    // one (fnCallLowerArrayCompare)
    if (objtype->tag == ArrayTag && argtype) {
        while (argtype->tag == RefTag)
            argtype = itypeGetTypeDcl(((RefNode*)argtype)->vtexp);
        char buf[256];
        return argtype->tag == ArrayTag
            && fnCallSliceElemNoEq(arrayElemType(objtype), buf, sizeof(buf)) == NULL;
    }
    // a tuple's, from the '==' that compares its elements (fnCallLowerTupleCompare)
    if (objtype->tag == TTupleTag)
        return 1;
    if (objtype->tag == ArrayRefTag) {
        char buf[256];
        return fnCallSliceElemNoEq(((RefNode*)objtype)->vtexp, buf, sizeof(buf)) == NULL;
    }
    return objtype->tag == StructTag
        && iNsTypeFindFnField((INsTypeNode*)objtype, neName) == NULL
        && iNsTypeFindFnField((INsTypeNode*)objtype, eqName) != NULL;
}

// A path through an instance of a generic module -- 'stack[i64].push(x)',
// 'stack[i64].count' -- collapsed as fnCallNameResPath collapses a path through
// any module, but here: the instance does not exist until type check makes it
// (genericMemoize), so name resolution left the member unbound. The member is
// looked up in the instance's namespace, a private one refused from outside the
// module, and the hop disappears: with no arguments the node becomes the bound
// name, and with arguments the callee. Returns 1 when the node was replaced
// outright (and checked), so the caller stops.
// The member a path through an instance of a generic module names, bound in
// the instance's namespace, or NULL when it names nothing there (reported)
static NameUseNode *fnCallInstanceMember(TypeCheckState *pstate, FnCallNode *node) {
    ModuleNode *mod = (ModuleNode*)nameUseGetDcl((NameUseNode*)node->objfn);
    NameUseNode *member = (NameUseNode*)node->methfld;
    member->dclnode = namespaceFind(&mod->namespace, member->namesym);
    if (member->dclnode == NULL) {
        errorMsgNode((INode*)member, ErrorUnkName,
            "The name %s does not refer to a declared name of module %s",
            &member->namesym->namestr, &mod->namesym->namestr);
        return NULL;
    }
    member->flags |= FlagQualified;
    ModuleNode *asker = pstate->fn ? dclInfoGetModule((INode*)pstate->fn) : NULL;
    if (asker != mod && inodeIsPrivate(member->dclnode))
        errorMsgNode((INode*)member, ErrorNotPublic,
            "%s is private to its module and may not be named from outside it.",
            &member->namesym->namestr);
    return member;
}

static int fnCallModuleInstancePath(TypeCheckState *pstate, FnCallNode **nodep) {
    FnCallNode *node = *nodep;
    NameUseNode *member = fnCallInstanceMember(pstate, node);
    if (member == NULL) {
        node->vtype = errorType;
        *((INode**)nodep) = (INode*)newErrorNode((INode*)node);
        return 1;
    }
    if (node->args == NULL) {
        *((INode**)nodep) = (INode*)member;
        inodeTypeCheckAny(pstate, (INode**)nodep);
        return 1;
    }
    node->objfn = (INode*)member;
    node->methfld = NULL;
    return 0;
}

// A path through an instance of a generic type to one of its functions --
// 'List[i64].empty()', 'Box[f32].make(1.)' -- collapsed as fnCallNameResPath
// collapses a path through any type, but here, for the reason a generic
// module's instance is (fnCallModuleInstancePath): the instance does not exist
// until type check makes it. The member is looked up in the instance's
// namespace, and the same rules apply as to a path through a type that was
// named: a private member is refused from outside the type's module, and a
// method of an enum or trait, which has no code of its own, is refused. Only a
// function is reached this way; any other member is left as it was, and
// diagnosed below as a path this does not collapse. Returns 1 when the node was
// replaced outright (and checked), so the caller stops.
// A call of a generic instance's function through a use of it naming brands,
// 'List[&'=a T].empty()': the instance's brands, named by place, are bound to them at the call
// (fnCallFinalizeArgs), not minted. Pairs of call and use, few at a time.
static INode **fnCallBrandPaths = NULL;
static uint32_t fnCallBrandPathCnt = 0;
static uint32_t fnCallBrandPathCap = 0;

static void fnCallBrandPathAdd(FnCallNode *call, INode *use) {
    if (!lifeTypeHasBrands(use))
        return;
    if (fnCallBrandPathCnt == fnCallBrandPathCap) {
        uint32_t cap = fnCallBrandPathCap ? fnCallBrandPathCap << 1 : 16;
        INode **grown = memAllocBlk(2 * cap * sizeof(INode*));
        if (fnCallBrandPathCnt)
            memcpy(grown, fnCallBrandPaths, 2 * fnCallBrandPathCnt * sizeof(INode*));
        fnCallBrandPaths = grown;
        fnCallBrandPathCap = cap;
    }
    fnCallBrandPaths[2 * fnCallBrandPathCnt] = (INode*)call;
    fnCallBrandPaths[2 * fnCallBrandPathCnt++ + 1] = use;
}

// The use a call was made through, taken off the list, or NULL
static INode *fnCallBrandPathTake(FnCallNode *call) {
    for (uint32_t i = fnCallBrandPathCnt; i-- > 0;) {
        if (fnCallBrandPaths[2 * i] == (INode*)call) {
            INode *use = fnCallBrandPaths[2 * i + 1];
            fnCallBrandPaths[2 * i] = fnCallBrandPaths[2 * (fnCallBrandPathCnt - 1)];
            fnCallBrandPaths[2 * i + 1] = fnCallBrandPaths[2 * (fnCallBrandPathCnt - 1) + 1];
            --fnCallBrandPathCnt;
            return use;
        }
    }
    return NULL;
}

static int fnCallTypeInstancePath(TypeCheckState *pstate, FnCallNode **nodep) {
    FnCallNode *node = *nodep;
    StructNode *inst = (StructNode*)nameUseGetDcl((NameUseNode*)node->objfn);
    if (lifeInvariantSeen)
        fnCallBrandPathAdd(node, node->objfn);
    NameUseNode *member = (NameUseNode*)node->methfld;
    INode *found = namespaceFind(&inst->namespace, member->namesym);
    // An instance of a generic actor ('Tally[i32]') is its handle, and a const of the actor's
    // braces is the state's: the instance's own, folded for its type arguments
    if (found == NULL) {
        ActorInfo *actor = actorOfHandle((INode*)inst);
        INode *astate = actor ? namespaceFind(&actor->state->namespace, member->namesym) : NULL;
        if (astate && astate->tag == ConstDclTag)
            found = astate;
    }
    // A const of the instance ('Vec3[f32].zero') is a path to it as a function is
    if (found == NULL || (found->tag != FnDclTag && found->tag != FnOverloadDclTag && found->tag != ConstDclTag
        && found->tag != AliasDclTag))
        return 0;
    member->dclnode = found;
    member->flags |= FlagQualified;
    ModuleNode *qualmod = dclInfoGetModule((INode*)inst);
    ModuleNode *asker = pstate->fn ? dclInfoGetModule((INode*)pstate->fn) : NULL;
    if (qualmod && qualmod != asker && inodeIsPrivate(found))
        errorMsgNode((INode*)member, ErrorNotPublic,
            "%s is private to its module and may not be named from outside it.",
            &member->namesym->namestr);
    if ((inst->flags & TraitType) && fnCallNamesMethod(found))
        errorMsgNode((INode*)member, ErrorAbstractMeth,
            "%s names a method of %s, which has no code of its own for it: each implementer or variant has its own copy. Call it on a value, or name it through a type that has it.",
            &member->namesym->namestr, &inst->namesym->namestr);
    if (node->args == NULL) {
        *((INode**)nodep) = (INode*)member;
        inodeTypeCheckAny(pstate, (INode**)nodep);
        return 1;
    }
    node->objfn = (INode*)member;
    node->methfld = NULL;
    return 0;
}

// The static functions of a generic type that a call names through the type
// itself, 'List.from(it)': the one function, or the candidates of an overload
// name that take no 'self'. NULL for any other call. Inside the type's own
// braces the clone has pointed the name at the instance's member, so a call
// there is not one of these.
static Nodes *fnCallGenericStatics(FnCallNode *node) {
    if (node->methfld != NULL || node->args == NULL || (node->flags & (FlagIndex | FlagOperator | FlagNew))
        || !isNameUseNode(node->objfn) || !(node->objfn->flags & FlagQualified))
        return NULL;
    INode *dcl = nameUseGetDcl((NameUseNode*)node->objfn);
    if (dcl == NULL || (dcl->tag != FnDclTag && dcl->tag != FnOverloadDclTag))
        return NULL;
    Nodes *statics = newNodes(2);
    INode **candp = &dcl;
    uint32_t cnt = 1;
    if (dcl->tag == FnOverloadDclTag) {
        candp = &nodesGet(((FnOverloadDclNode*)dcl)->overloads, 0);
        cnt = ((FnOverloadDclNode*)dcl)->overloads->used;
    }
    for (; cnt; --cnt, ++candp) {
        INode *owner = (*candp)->tag == FnDclTag ? inodeGetOwner(*candp) : NULL;
        if (owner && owner->tag == StructTag && ((StructNode*)owner)->genericinfo
            && !((*candp)->flags & FlagMethFld))
            nodesAdd(&statics, *candp);
    }
    return statics->used ? statics : NULL;
}

// 'List.from(it)' is 'List[T].from(it)', its T inferred from the arguments,
// already checked, the bounds and the expected type (genericInferOwner): the
// node is rewritten to the path through the instance, which goes on as one
// written out does. Of an overload name only the candidates that inferred the
// instance compete. Returns 0 once refused.
static int fnCallInferOwner(TypeCheckState *pstate, FnCallNode **nodep, Nodes *statics, INode *expectType) {
    FnCallNode *node = *nodep;
    INode **argsp;
    uint32_t cnt;
    node->vtype = errorType;    // until a value is known to come of it
    if (namedValRefuseArgs(node->args, "a call"))
        return 0;
    for (nodesFor(node->args, cnt, argsp)) {
        if (!isExpNode(*argsp)) {
            errorMsgNode(*argsp, ErrorNotTyped, "Expected a typed expression.");
            return 0;
        }
        if (inodeIsError(*argsp))
            return 0;
    }
    NameUseNode *fnuse = (NameUseNode*)node->objfn;
    Name *membername = inodeGetName(nameUseGetDcl(fnuse));
    Nodes *inferred;
    INode *instance = genericInferOwner(pstate, node, statics, expectType, &inferred);
    if (instance == NULL)
        return 0;
    INode *member = (INode*)newMemberUseNode(membername);
    inodeLexCopy(member, (INode*)fnuse);
    node->objfn = instance;
    node->methfld = member;
    node->vtype = unknownType;
    if (fnCallTypeInstancePath(pstate, nodep))
        return 0;
    // The instance's own members of those candidates: a clone keeps where its
    // source is written
    INode *dcl = node->methfld == NULL ? nameUseGetDcl((NameUseNode*)node->objfn) : NULL;
    Nodes *kept = newNodes(inferred->used);
    if (dcl && dcl->tag == FnOverloadDclTag) {
        INode **memberp, **candp;
        uint32_t membercnt, candcnt;
        for (nodesFor(((FnOverloadDclNode*)dcl)->overloads, membercnt, memberp)) {
            for (nodesFor(inferred, candcnt, candp)) {
                if ((*memberp)->srcp == (*candp)->srcp)
                    nodesAdd(&kept, *memberp);
            }
        }
    }
    else if (dcl)
        nodesAdd(&kept, dcl);
    if (kept->used == 0) {
        // The instance was made without it, its 'where' clause unmet
        if (!genericReportAbsent(member, itypeGetTypeDcl(instance), membername))
            errorMsgNode(member, ErrorUnkName, "The type this call infers has no %s.", &membername->namestr);
        node->vtype = errorType;
        return 0;
    }
    NameUseNode *bound = (NameUseNode*)node->objfn;
    if (kept->used == 1) {
        INode *only = nodesGet(kept, 0);
        bound->dclnode = only;
        if (only->tag == FnDclTag)
            bound->namesym = ((FnDclNode*)only)->namesym;
    }
    else if (kept->used < ((FnOverloadDclNode*)dcl)->overloads->used) {
        FnOverloadDclNode *competing = newFnOverloadDclNode(((FnOverloadDclNode*)dcl)->namesym);
        inodeLexCopy((INode*)competing, dcl);
        competing->overloads = kept;
        bound->dclnode = (INode*)competing;
    }
    return 1;
}

// 'u64.from(count)': a number type's conversion, the method of the type that
// takes the value to convert. Every number type has one, taking any number
// (bool's also a reference or a pointer). Lowered here,
// once the receiver is known to be a number type -- named directly, through an
// alias, or as the argument a type parameter has in an instance, since name
// resolution sees only the parameter -- into the conversion node: a type
// literal whose type is the number, which generation expands with
// genlConvert. The value is checked with no expected type, so an untyped
// literal keeps its i32 default and is converted from that. Returns 1 when the
// node was handled, lowered or refused, so the caller stops.
static int fnCallNumberFrom(TypeCheckState *pstate, FnCallNode **nodep) {
    FnCallNode *node = *nodep;
    if (!isTypeNode(node->objfn) || ((NameUseNode*)node->methfld)->namesym != fromName)
        return 0;
    INode *nbrtype = itypeGetTypeDcl(node->objfn);
    if (nbrtype->tag != IntNbrTag && nbrtype->tag != UintNbrTag && nbrtype->tag != FloatNbrTag)
        return 0;
    Name *written = isNameUseNode(node->objfn) ? ((NameUseNode*)node->objfn)->namesym : ((NbrNode*)nbrtype)->namesym;
    // Whatever goes wrong below, the expression is a value of the number type
    node->vtype = node->objfn;

    if (node->args == NULL || node->args->used != 1) {
        errorMsgNode(node->args == NULL ? node->methfld : (INode*)node, ErrorNbrFrom,
            "%s.from converts one value: %s.from(value)", &written->namestr, &written->namestr);
        return 1;
    }
    if (namedValRefuseArgs(node->args, "a call"))
        return 1;
    INode **argp = &nodesGet(node->args, 0);
    inodeTypeCheckAny(pstate, argp);
    if (!isExpNode(*argp)) {
        errorMsgNode(*argp, ErrorNotTyped, "Expected a typed expression.");
        return 1;
    }
    if (inodeIsError(*argp))
        return 1;

    node->methfld = NULL;
    node->tag = TypeLitTag;
    if (!typeLitNbrFromCheck(node, nbrtype))
        return 1;
    // A float into an integer, or a number into a char, takes a value for every
    // input at run time (saturating; U+FFFD). A constant with no such value is
    // refused here, in any expression, as a 'const' is, rather than left to the
    // run time's answer (Bug 43). One that has a value stays what it is.
    INode *srctype = itypeGetTypeDcl(((IExpNode*)nodesGet(node->args, 0))->vtype);
    if ((nbrtype == (INode*)charType && srctype != (INode*)charType)
        || (srctype->tag == FloatNbrTag && nbrtype != (INode*)boolType && (nbrtype->tag == IntNbrTag || nbrtype->tag == UintNbrTag)))
        litFoldConst((INode**)nodep);
    return 1;
}

// Core's struct of this name, or NULL. Core's module is reached through its
// 'str', which the compiler adopts from it.
static INode *fnCallCoreStruct(char *name) {
    ModuleNode *mod = dclInfoGetModule((INode*)strTypeDcl);
    if (mod == NULL || mod->namesym != nametblFind("core", 4))
        return NULL;
    INode *found = namespaceFind(&mod->namespace, nametblFind(name, strlen(name)));
    return found && found->tag == StructTag ? found : NULL;
}

// Is this a number type that reads text and converts checked: any of them but
// bool and char, which are no quantities?
static int fnCallIsQuantity(INode *type) {
    return (type->tag == IntNbrTag || type->tag == FloatNbrTag
        || (type->tag == UintNbrTag && type != (INode*)boolType && type != (INode*)charType));
}

// 'i32.parse(text)' and 'u8.tryFrom(x)': a number type's reading of text and its
// checked conversion. A number type's methods are built in and hold no body
// written in Cone, so the call is rewritten, once the receiver is known to be a
// number type -- named directly, through an alias, or as the argument a type
// parameter has in an instance -- to the same static function of core's
// 'NumberConv[T]': 'NumberConv[i32].parse(text)', 'NumberConv[u8].tryFrom(x)'.
// That is an ordinary path through an instance of a generic struct, and the
// source type of a tryFrom is inferred by the call from its argument as any
// generic function's type parameter is. The argument is not checked here, so it
// is checked once. Returns 1 when the node was handled, lowered or refused, so
// the caller stops.
static int fnCallNumberConvert(TypeCheckState *pstate, FnCallNode **nodep) {
    FnCallNode *node = *nodep;
    if (!isTypeNode(node->objfn) || node->methfld == NULL || !isNameUseNode(node->methfld))
        return 0;
    Name *method = ((NameUseNode*)node->methfld)->namesym;
    int isparse = method == parseName;
    if (!isparse && method != tryFromName)
        return 0;
    INode *nbrtype = itypeGetTypeDcl(node->objfn);
    if (!fnCallIsQuantity(nbrtype))
        return 0;
    Name *written = isNameUseNode(node->objfn) ? ((NameUseNode*)node->objfn)->namesym : ((NbrNode*)nbrtype)->namesym;
    // Whatever goes wrong below, the expression has no type to give
    node->vtype = errorType;

    if (node->args == NULL || node->args->used != 1) {
        errorMsgNode(node->args == NULL ? node->methfld : (INode*)node,
            isparse ? ErrorNbrParse : ErrorNbrTryFrom,
            isparse ? "%s.parse reads one text: %s.parse(text)" : "%s.tryFrom converts one number: %s.tryFrom(value)",
            &written->namestr, &written->namestr);
        return 1;
    }
    if (namedValRefuseArgs(node->args, "a call"))
        return 1;
    INode *target = fnCallCoreStruct("NumberConv");
    if (target == NULL) {
        errorMsgNode((INode*)node, ErrorNoMbr,
            "core has no `NumberConv`, which a number's `%s` is made through.", &method->namestr);
        return 1;
    }

    // 'NumberConv[i32]': the generic struct given the number type
    NameUseNode *structuse = newNameUseNode(((StructNode*)target)->namesym);
    inodeLexCopy((INode*)structuse, node->objfn);
    structuse->dclnode = target;
    FnCallNode *inst = newFnCallNode((INode*)structuse, 1);
    inodeLexCopy((INode*)inst, node->objfn);
    inst->flags |= FlagIndex;
    nodesAdd(&inst->args, nbrtype);
    node->objfn = (INode*)inst;
    node->vtype = unknownType;
    inodeTypeCheckAny(pstate, (INode**)nodep);
    return 1;
}

// 'f32.fromBits(b)': a static function the compiler declares on a number type
// other than 'from'. The path is collapsed to the function as one through a
// struct is (fnCallNameResPath), and the call goes on as any call of a function.
// A name the type does not declare as a static function is left as it was, and
// diagnosed as a path this does not collapse. Returns 1 when collapsed.
// 'f64.pi', 'u32.maxValue': a constant the compiler declares on a number type
// (corenumber.c, nbrConstants), named with no call. The path becomes the bound
// name of the constant, which type check folds to its literal. Through a type
// parameter ('T.maxValue') this is reached once the instance has the number as T.
// A name the type has no constant of is left, and diagnosed as a path this does
// not collapse. Returns 1 when the node was replaced and checked.
static int fnCallNumberConst(TypeCheckState *pstate, FnCallNode **nodep) {
    FnCallNode *node = *nodep;
    if (node->args != NULL || (node->flags & FlagIndex) || !isTypeNode(node->objfn)
        || node->methfld == NULL || !isNameUseNode(node->methfld))
        return 0;
    INode *nbrtype = itypeGetTypeDcl(node->objfn);
    if (nbrtype->tag != IntNbrTag && nbrtype->tag != UintNbrTag && nbrtype->tag != FloatNbrTag)
        return 0;
    NameUseNode *member = (NameUseNode*)node->methfld;
    INode *found = namespaceFind(&((NbrNode*)nbrtype)->namespace, member->namesym);
    if (found == NULL) {
        errorMsgNode((INode*)member, ErrorNoMbr, "%s has no constant or member named %s.",
            &((NbrNode*)nbrtype)->namesym->namestr, &member->namesym->namestr);
        *((INode**)nodep) = newErrorNode((INode*)node);
        return 1;
    }
    if (found->tag != ConstDclTag)
        return 0;
    member->dclnode = found;
    member->flags |= FlagQualified;
    *((INode**)nodep) = (INode*)member;
    inodeTypeCheckAny(pstate, (INode**)nodep);
    return 1;
}

static int fnCallNumberStatic(FnCallNode *node) {
    if (!isTypeNode(node->objfn))
        return 0;
    INode *nbrtype = itypeGetTypeDcl(node->objfn);
    if (nbrtype->tag != IntNbrTag && nbrtype->tag != UintNbrTag && nbrtype->tag != FloatNbrTag)
        return 0;
    NameUseNode *member = (NameUseNode*)node->methfld;
    INode *found = iNsTypeFindFnField((INsTypeNode*)nbrtype, member->namesym);
    if (found == NULL || found->tag != FnDclTag || (found->flags & FlagMethFld))
        return 0;
    member->dclnode = found;
    member->flags |= FlagQualified;
    node->objfn = (INode*)member;
    node->methfld = NULL;
    return 1;
}

// Is this, name resolved but not yet type checked, a type or module, or an
// instance of a generic one -- a path's base rather than a receiver?
static int fnCallIsPathBase(INode *node) {
    if (node->tag == FnCallTag && (node->flags & FlagIndex))
        node = ((FnCallNode*)node)->objfn;
    return isNameUseNode(node) && (isTypeNode(node) || nameUseNames(node, ModuleTag));
}

// Type arguments given to a method called on a receiver: 'h.pick[i32](6)', or
// 'h.pick[i32]' taking no arguments. The parser reads the member access
// 'h.pick' with no arguments, indexes it by the type arguments, and applies the
// call to that. A type is never an index, so a member access indexed by one is
// a generic method given its type arguments, and this lowers the whole of it --
// the call when there is one, else the index -- to the one method call
// 'h.pick(6)' calling the instance they name. The receiver is checked here, to
// learn what the name is, so the lowering is finished here too rather than
// handed back to check the receiver again. A member that is not a generic
// method is refused, which it was before: a type is not a value to index with.
// A path through a type or a module, 'Box[i64].make[i32]', is not a receiver
// and is left alone. Returns 1 when the node was handled.
static int fnCallMethodTypeArgs(TypeCheckState *pstate, FnCallNode **nodep) {
    FnCallNode *node = *nodep;
    FnCallNode *index = node;
    if (node->methfld == NULL && !(node->flags & FlagIndex) && node->objfn->tag == FnCallTag)
        index = (FnCallNode*)node->objfn;
    if (!(index->flags & FlagIndex) || (index->flags & (FlagRange | FlagBorrow))
        || index->methfld != NULL || index->objfn->tag != FnCallTag)
        return 0;
    // Type arguments, or numbers, 'h.pick[3]': told from an index only by
    // the name being a generic method taking a number, and then by the
    // receiver's type
    int numargs = 0;
    if (!fnCallHasTypeArgs(index)) {
        if (index->args == NULL || index->args->used == 0)
            return 0;
        INode **litp;
        uint32_t litcnt;
        for (nodesFor(index->args, litcnt, litp))
            if ((*litp)->tag != ULitTag)
                return 0;
        numargs = 1;
    }
    FnCallNode *member = (FnCallNode*)index->objfn;
    if (member->methfld == NULL || !isNameUseNode(member->methfld) || member->args != NULL
        || (member->flags & (FlagOperator | FlagIndex)) || fnCallIsPathBase(member->objfn))
        return 0;
    if (numargs && !genericValueFnNamed(((NameUseNode*)member->methfld)->namesym))
        return 0;

    inodeTypeCheckAny(pstate, &member->objfn);
    if (inodeIsError(member->objfn)) {
        node->vtype = errorType;
        return 1;
    }
    fnCallReadThroughRefs(member);
    NameUseNode *methfld = (NameUseNode*)member->methfld;
    INode *rcvtype = isExpNode(member->objfn) ? iexpGetDerefTypeDcl(member->objfn) : NULL;
    // An array or a slice has the methods of core's body 'Array[T]' (numbers
    // only: type arguments written to a method of an array's body are refused
    // as they were)
    INode *bodytype = NULL;
    if (numargs && rcvtype && !isMethodType(rcvtype)) {
        bodytype = fnCallSliceBodyOf(pstate, member);
        rcvtype = bodytype;
    }
    INode *found = rcvtype && isMethodType(rcvtype)
        ? aliasDclResolve(iNsTypeFindFnField((INsTypeNode*)rcvtype, methfld->namesym)) : NULL;
    // Numbers after a name that is not a generic method taking a number, on
    // this receiver, are an index, as they were. The receiver has been checked,
    // once, and the member's own check will not walk it again.
    if (numargs && (found == NULL || found->tag != FnDclTag || !(found->flags & FlagMethFld)
        || !genericHasValueParm(((FnDclNode*)found)->genericinfo))) {
        member->flags |= FlagRcvChecked;
        return 0;
    }
    // 'x.m[i32](y)': a macro method given its type arguments, declared in the
    // receiver's type itself (one folded in from a field is not reached this way)
    if (found && found->tag == MacroDclTag && (found->flags & FlagMethFld)
        && iNsTypeFindFnField((INsTypeNode*)rcvtype, methfld->namesym) == found) {
        Nodes *macrotypeargs = index->args;
        inodeLexCopy((INode*)node, (INode*)member);
        node->objfn = member->objfn;
        node->methfld = (INode*)methfld;
        if (node == index)
            node->args = NULL;
        node->flags &= ~FlagIndex;
        macroMethodTypeCheck(pstate, nodep, (MacroDclNode*)found, macrotypeargs);
        return 1;
    }
    if (found == NULL || found->tag != FnDclTag || !(found->flags & FlagMethFld)
        || ((FnDclNode*)found)->genericinfo == NULL) {
        errorMsgNode(nodesGet(index->args, 0), ErrorNotTyped,
            "Expected a typed expression: `%s` is not a generic method, so it takes no type arguments.",
            &methfld->namesym->namestr);
        node->vtype = errorType;
        return 1;
    }

    // One method call: the receiver, the member, and the call's own arguments,
    // positioned where 'h.pick(6)' would be
    Nodes *typeargs = index->args;
    inodeLexCopy((INode*)node, (INode*)member);
    node->objfn = member->objfn;
    node->methfld = (INode*)methfld;
    if (node == index)
        node->args = NULL;
    node->flags &= ~FlagIndex;

    INode **argsp;
    uint32_t cnt;
    int badarg = 0;
    if (node->args) {
        for (nodesFor(node->args, cnt, argsp)) {
            inodeTypeCheckAny(pstate, argsp);
            if (!isExpNode(*argsp)) {
                errorMsgNode(*argsp, ErrorNotTyped, "Expected a typed expression.");
                badarg = 1;
            }
        }
    }
    if (badarg || namedValRefuseArgs(node->args, "a call")) {
        node->vtype = errorType;
        return 1;
    }

    // The type arguments are checked as a generic function's are before it is
    // instantiated, so a written instance, 'Box[i32]', is the type it names
    for (nodesFor(typeargs, cnt, argsp))
        inodeTypeCheckAny(pstate, argsp);

    methfld->dclnode = (INode*)genericMethodInstance(pstate, node, (FnDclNode*)found, typeargs, unknownType);
    if (methfld->dclnode == NULL) {
        node->vtype = errorType;
        return 1;
    }
    if (bodytype)
        fnCallLowerSliceMethod(pstate, node);
    else
        fnCallLowerMethod(pstate, node);
    return 1;
}

// The field a struct literal's argument gives a value to, as
// typeLitStructReorder will match it: a named value by its name, a value by
// position among the fields a literal writes (not a discriminant) when no named
// value comes before it. NULL where no field is certain yet.
FieldDclNode *fnCallTypeLitField(StructNode *strnode, Nodes *args, uint32_t argi) {
    INode *arg = nodesGet(args, argi);
    Name *name = arg->tag == NamedValTag ? ((NameUseNode*)((NamedValNode*)arg)->name)->namesym : NULL;
    if (name == NULL) {
        for (uint32_t i = 0; i < argi; i++)
            if (nodesGet(args, i)->tag == NamedValTag)
                return NULL;
    }
    uint32_t pos = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&strnode->fields, cnt, nodesp)) {
        FieldDclNode *field = (FieldDclNode *)*nodesp;
        if (field->flags & IsTagField)
            continue;
        if (name ? field->namesym == name : pos == argi)
            return field;
        ++pos;
    }
    return NULL;
}

// Does this argument name a permission, 'mut' in 'Rc[mut, Node]'?
static int fnCallArgIsPerm(INode *arg) {
    return arg != NULL && isNameUseNode(arg) && nameUseNames(arg, PermTag);
}

// A permission given in the brackets of anything but a region: a permission is
// a type, so a generic would otherwise take it as a type argument, and only a
// managed reference type has a slot for one. Reported, and the node becomes
// the error it is.
int fnCallRefusePermArg(FnCallNode **nodep) {
    FnCallNode *node = *nodep;
    if (!(node->flags & FlagIndex) || node->args == NULL)
        return 0;
    INode **argsp;
    uint32_t cnt;
    for (nodesFor(node->args, cnt, argsp)) {
        if (fnCallArgIsPerm(*argsp)) {
            Name *head = isNameUseNode(node->objfn) ? ((NameUseNode*)node->objfn)->namesym : NULL;
            // A region's head whose other argument is a value, not a type
            if (itypeManagedRefRegion((INode*)node) != NULL)
                errorMsgNode((INode*)node, ErrorRefTypeArgs,
                    "A managed reference type takes a permission, which may be left out, and a value type: '%s[%s, T]'.",
                    head ? &head->namestr : "R", &((NameUseNode*)*argsp)->namesym->namestr);
            else
                errorMsgNode(*argsp, ErrorPermNotRegion,
                    "%s%sA permission is given only to a region, a struct declaring 'is RegionRef', as a managed reference type's first argument: 'Rc[%s, T]'.",
                    head ? &head->namestr : "", head ? " is not a region. " : "",
                    &((NameUseNode*)*argsp)->namesym->namestr);
            *((INode**)nodep) = newErrorNode((INode*)node);
            return 1;
        }
    }
    return 0;
}

// The markers written after a type in a reference type's brackets,
// 'Uni[Shape + Sendable + Shareable]' (the parser joins them with '+', as
// any sum): the type they follow is returned and the markers, RefMark bits, are
// put in *marks. A '+' joining anything but a marker is reported, and the
// operands that are not markers are left in place.
static INode *fnCallMarkSplit(INode *arg, uint8_t *marks) {
    while (arg->tag == FnCallTag && (arg->flags & FlagOperator)
        && ((FnCallNode*)arg)->methfld != NULL && isNameUseNode(((FnCallNode*)arg)->methfld)
        && ((NameUseNode*)((FnCallNode*)arg)->methfld)->namesym == plusName
        && ((FnCallNode*)arg)->args != NULL && ((FnCallNode*)arg)->args->used == 1
        && ((FnCallNode*)arg)->objfn != NULL) {
        FnCallNode *sum = (FnCallNode*)arg;
        INode *right = nodesGet(sum->args, 0);
        INode *rightdcl = isNameUseNode(right) ? nameUseGetDcl((NameUseNode*)right) : NULL;
        uint8_t mark = rightdcl == (INode*)sendableTrait ? RefMarkSendable
            : rightdcl == (INode*)shareableTrait ? RefMarkShareable
            : rightdcl == (INode*)shapeKeepingTrait ? RefMarkShapeKeeping : 0;
        if (mark == 0) {
            // A sum of values: not ours. A type that is no marker is refused, and left off
            if (!(isNameUseNode(right) && rightdcl != NULL && isTypeNode(right)))
                return arg;
            errorMsgNode(right, ErrorMarkUse,
                "After a '+' in a reference type go the markers of the value it points at, '+ Sendable', '+ Shareable' and '+ ShapeKeeping'; other traits are not intersected yet.");
        }
        *marks |= mark;
        arg = sum->objfn;
    }
    return arg;
}

// Lower a managed reference type, 'Rc[Node]' or 'Rc[mut, Node]', into the
// reference node it names, and type check that. The region is the head; the
// brackets hold an optional permission, 'uni' when it is left out, then the
// value type. The reference is virtual exactly when the value type is an open
// trait: an enum is a trait to the compiler too, and a reference to one is thin.
// A virtual one may say what the value behind it is, 'Uni[fn() + Sendable]'.
// From here on nothing downstream sees how the type was written.
static void fnCallLowerManagedRef(TypeCheckState *pstate, FnCallNode **nodep) {
    FnCallNode *node = *nodep;
    Nodes *args = node->args;
    INode *perm = NULL;
    uint8_t marks = 0;
    INode *vtype = fnCallMarkSplit(nodesGet(args, args->used - 1), &marks);
    Name *regname = ((StructNode*)itypeManagedRefRegion((INode*)node))->namesym;
    if (args->used > 2)
        errorMsgNode(nodesGet(args, 2), ErrorRefTypeArgs,
            "A managed reference type takes a permission, which may be left out, and a value type: '%s[mut, T]' or '%s[T]'.",
            &regname->namestr, &regname->namestr);
    // The first of two is the permission: a static one, or a struct standing in
    // the slot as the unbuilt dynamic permissions do (refThreadBinds), which the
    // '+R-Lock T' spelling took and which a traced region's rules judge
    if (args->used >= 2) {
        INode *first = nodesGet(args, 0);
        INode *firstdcl = isNameUseNode(first) ? nameUseGetDcl((NameUseNode*)first) : NULL;
        if (fnCallArgIsPerm(first)
            || (firstdcl && firstdcl->tag == StructTag && !(firstdcl->flags & TraitType)))
            perm = first;
        else
            errorMsgNode(first, ErrorRefTypePerm,
                "A managed reference type's first of two arguments is its permission: '%s[mut, T]'.",
                &regname->namestr);
    }
    // Left out, the permission is the reference's to settle once it knows what
    // it refers to: 'uni', or 'imm' where the type declares Immutable
    // (refTypeCheck)
    if (perm == NULL)
        perm = unknownType;
    if (fnCallArgIsPerm(vtype)) {
        errorMsgNode(vtype, ErrorRefTypePerm,
            "A managed reference type's last argument is the type it refers to, not a permission: '%s[%s, T]'.",
            &regname->namestr, &((NameUseNode*)vtype)->namesym->namestr);
        *((INode**)nodep) = newErrorNode((INode*)node);
        return;
    }

    // The value type is checked first, since whether it is an open trait decides
    // the reference's shape, and a generic trait's instance exists only once
    // checked. A type under check that refers to itself, 'next Rc[Node]', finds
    // Node in progress, as a reference always has. It is the reference's
    // target, so it is not laid out while a layout is in flight
    // (refTargetTypeCheck).
    uint16_t tag = RefTag;
    if (refTargetTypeCheck(pstate, &vtype, NULL)) {
        INode *vdcl = itypeGetTypeDcl(vtype);
        if (vdcl->tag == StructTag && (vdcl->flags & TraitType) && !(vdcl->flags & HasTagField))
            tag = VirtRefTag;
        // 'Uni[fn(i32) i32]': an owner of anything callable with that signature
        else if (vdcl->tag == FnSigTag)
            tag = VirtRefTag;
    }
    else {
        // Reported where the value type was written; the type stands as the error
        *((INode**)nodep) = newErrorNode((INode*)node);
        return;
    }

    if (marks && tag != VirtRefTag) {
        errorMsgNode((INode*)node, ErrorMarkUse,
            "A marker after a '+' says what the value behind a virtual reference is, since its type is hidden: %s[...] here refers to %s, a type that is known, so ask it of the type, 'T is %s', where it is written.",
            &regname->namestr, isNameUseNode(vtype) ? &((NameUseNode*)vtype)->namesym->namestr : "a type",
            (marks & RefMarkSendable) ? "Sendable" : (marks & RefMarkShareable) ? "Shareable" : "ShapeKeeping");
        *((INode**)nodep) = newErrorNode((INode*)node);
        return;
    }
    RefNode *ref = newRefNode(tag);
    inodeLexCopy((INode*)ref, (INode*)node);
    ref->region = node->objfn;
    ref->perm = perm;
    ref->vtexp = vtype;
    ref->marks = marks;
    *((INode**)nodep) = (INode*)ref;
    inodeTypeCheckAny(pstate, (INode**)nodep);
}

// The signature of the callable a candidate takes at parameter 'pos' (counting
// a method's self): the function reference's, a callable reference's, or the
// signature bound of the type parameter it is (or is a reference to). NULL
// where the parameter is not callable.
static FnSigNode *fnCallCallableParm(FnDclNode *cand, uint32_t pos) {
    FnSigNode *sig = (FnSigNode*)itypeGetTypeDcl(cand->vtype);
    if (pos >= sig->parms->used)
        return NULL;
    if (cand->genericinfo) {
        INode *refperm;
        FnSigNode *bound = genericParmBound(cand, pos, &refperm);
        if (bound == NULL) {
            Name *method;
            uint32_t count;
            StructNode *trait = genericParmTraitBound(cand, pos, &refperm);
            bound = trait ? closureTraitSig(trait, &method, &count) : NULL;
        }
        return bound;
    }
    INode *ptype = iexpGetTypeDcl(nodesGet(sig->parms, pos));
    if (ptype->tag == RefTag) {
        INode *target = itypeGetTypeDcl(((RefNode*)ptype)->vtexp);
        if (target->tag == FnSigTag)
            return (FnSigNode*)target;
    }
    if (ptype->tag == VirtRefTag) {
        INode *target = itypeGetTypeDcl(((RefNode*)ptype)->vtexp);
        Name *method;
        uint32_t count;
        return target->tag == StructTag ? closureTraitSig((StructNode*)target, &method, &count) : NULL;
    }
    return NULL;
}

// Can a value of this type be called: a function reference, a reference or owner
// of a callable ('&<fn(...)', 'Uni[fn(...)]'), or a struct with a '()'?
static int fnCallTypeCallable(INode *type) {
    if (type == NULL || type == unknownType || !isTypeNode(type))
        return 1;
    INode *dcl = itypeGetTypeDcl(type);
    if (dcl->tag == VirtRefTag)
        return 1;
    if (dcl->tag == RefTag)
        dcl = itypeGetTypeDcl(((RefNode*)dcl)->vtexp);
    if (dcl->tag == FnSigTag)
        return 1;
    if (dcl->tag != StructTag)
        return 0;
    INode *call = iNsTypeFindFnField((INsTypeNode*)dcl, parensName);
    return call != NULL && (call->tag == FnDclTag || call->tag == FnOverloadDclTag || call->tag == AliasDclTag);
}

// 't.profile(3.)', where 'profile' is a field of the receiver: the call is of what
// the field holds, as '(t.profile)(3.)' is. The call's receiver becomes the field's
// access. Answers 0, having reported it, when the field holds nothing callable.
static int fnCallFieldCall(TypeCheckState *pstate, FnCallNode *node, FieldDclNode *fld, INode *rcvtype) {
    if (!fnCallTypeCallable(fld->vtype)) {
        char held[200] = "";
        itypeSpellCat(held, sizeof(held), fld->vtype, 0);
        errorMsgNode((INode*)node, ErrorFldArgs,
            "`%s` is a field of %s holding %s, which is not callable, so it takes no arguments. A field is called when it holds a function reference, a `&<fn(...)`, a `Uni[fn(...)]` or `Rc[fn(...)]`, or a struct with a `()` method.",
            &fld->namesym->namestr, itypeName(rcvtype), held);
        node->vtype = errorType;
        return 0;
    }
    FnCallNode *access = newFnCallNode(node->objfn, 0);
    inodeLexCopy((INode*)access, (INode*)node);
    access->methfld = node->methfld;
    node->objfn = (INode*)access;
    node->methfld = NULL;
    return 1;
}

// A parameter that takes a borrowed callable, '&<fn(x: i32) i32' or '&<mut fn(...)':
// the signature a closure literal given to it is to fit, and the permission it
// is lent with. A parameter that takes a borrowed trait with one method,
// '&<Shape', is the same: the literal fills the method, whose name is in
// '*method'. NULL for any other parameter; '*bad' is the trait of a borrowed
// virtual reference a literal cannot fill (it has not exactly one method).
static FnSigNode *fnCallLendParm(INode *ptype, INode **lendperm, Name **method, StructNode **filled, StructNode **bad) {
    *method = NULL;
    *filled = NULL;
    *bad = NULL;
    if (ptype == NULL || ptype == unknownType || !isTypeNode(ptype))
        return NULL;
    INode *dcl = itypeGetTypeDcl(ptype);
    if (dcl->tag != VirtRefTag || itypeGetTypeDcl(((RefNode*)dcl)->region) != (INode*)borrowRef)
        return NULL;
    FnSigNode *sig = fnSigOfCallTrait(((RefNode*)dcl)->vtexp);
    if (sig == NULL) {
        StructNode *trait = (StructNode*)itypeGetTypeDcl(((RefNode*)dcl)->vtexp);
        uint32_t count;
        if (trait->tag != StructTag || !(trait->flags & TraitType))
            return NULL;
        sig = closureTraitSig(trait, method, &count);
        if (sig == NULL) {
            *bad = trait;
            return NULL;
        }
        *filled = trait;
    }
    *lendperm = (INode*)newPermUseNode((PermNode*)itypeGetTypeDcl(((RefNode*)dcl)->perm));
    return sig;
}

// A closure literal wanted where 'trait' is, which has not exactly one method for
// it to fill: refused, naming what the trait has
void fnCallClosureTraitRefused(INode *lit, StructNode *trait) {
    Name *method;
    uint32_t count;
    closureTraitSig(trait, &method, &count);
    if (count == 0)
        errorMsgNode(lit, ErrorClosureTrait,
            "A closure fills a trait that has one required method, and %s has none.", &trait->namesym->namestr);
    else
        errorMsgNode(lit, ErrorClosureTrait,
            "A closure fills a trait that has exactly one required method and no field (any default methods come with it), and %s has %u required methods and fields (the first required method is `%s`): write a struct that implements it.",
            &trait->namesym->namestr, count, method ? &method->namestr : "...");
}

// Check a closure literal given as an argument to a parameter of type 'ptype'.
// Where that parameter takes a borrowed callable, the literal is lent to it as
// a temporary of the statement, as a borrow of it would be.
static void fnCallCheckClosureArg(TypeCheckState *pstate, INode **argp, INode *ptype) {
    INode *lendperm;
    Name *method;
    StructNode *bad;
    StructNode *filled;
    FnSigNode *sig = fnCallLendParm(ptype, &lendperm, &method, &filled, &bad);
    if (bad) {
        fnCallClosureTraitRefused(*argp, bad);
        *argp = newErrorNode(*argp);
        return;
    }
    if (sig == NULL) {
        inodeTypeCheck(pstate, argp, ptype);
        return;
    }
    INode *lit = *argp;
    *argp = (INode*)newRefNodeFull(BorrowTag, lit, borrowRef, lendperm, lit);
    closureHint = sig;
    closureMethod = method;
    closureTrait = filled;
    inodeTypeCheck(pstate, argp, unknownType);
    closureHint = NULL;
    closureMethod = NULL;
    closureTrait = NULL;
    // A literal that failed is reported once; the lent borrow of it is no argument to coerce
    if ((*argp)->tag == BorrowTag && inodeIsError(((RefNode*)*argp)->vtexp))
        *argp = newErrorNode(*argp);
}

// The overload a closure literal written as argument 'argi' calls for. It is
// considered against the overloads whose parameter there is callable, so a
// number's overload never takes it; among those, the one taking as many
// parameters as the literal writes; and where several remain, the literal
// written with its parameters' types picks the one with exactly them. Its body
// is checked against none of them. NULL once the refusal is reported.
static FnDclNode *fnCallClosureOverload(TypeCheckState *pstate, FnCallNode *node, INode *binding,
        uint32_t firstparm, uint32_t argi) {
    ClosureNode *clo = (ClosureNode*)nodesGet(node->args, argi);
    fnCallDemandCandidates(binding);
    INode **candp;
    uint32_t ncand;
    if (binding->tag == FnDclTag) {
        candp = &binding;
        ncand = 1;
    }
    else {
        candp = &nodesGet(((FnOverloadDclNode*)binding)->overloads, 0);
        ncand = ((FnOverloadDclNode*)binding)->overloads->used;
    }
    Name *written = binding->tag == FnDclTag ? ((FnDclNode*)binding)->namesym : ((FnOverloadDclNode*)binding)->namesym;
    uint32_t nclo = closureParmCount(clo);
    FnDclNode *viable[32];
    uint32_t nviable = 0;
    uint32_t j;
    // Only where no candidate takes the other arguments as written are they
    // asked again, lending a plain value to a '&T' parameter (borrowLendMatches)
    for (int lend = 0; lend < 2 && nviable == 0; ++lend) {
        for (uint32_t c = 0; c < ncand; ++c) {
            FnDclNode *cand = (FnDclNode*)candp[c];
            FnSigNode *sig = (FnSigNode*)itypeGetTypeDcl(cand->vtype);
            if (node->args->used + firstparm > sig->parms->used)
                continue;
            FnSigNode *callable = fnCallCallableParm(cand, firstparm + argi);
            if (callable == NULL || callable->parms->used != nclo)
                continue;
            // A generic is judged by what its other arguments give its type parameters
            borrowLendSelecting(lend);
            int fits = !cand->genericinfo || genericOverloadViable(cand, NULL, node->args, firstparm);
            borrowLendSelecting(0);
            for (j = 0; j < node->args->used && !cand->genericinfo; ++j) {
                INode **argp = &nodesGet(node->args, j);
                if (j == argi || (*argp)->tag == ClosureTag || !isExpNode(*argp))
                    continue;
                INode *parmtype = ((VarDclNode*)nodesGet(sig->parms, firstparm + j))->vtype;
                if (iexpMatches(argp, parmtype, Coercion) == NoMatch
                    && !(lend && borrowLendMatches(*argp, parmtype)))
                    fits = 0;
            }
            if (fits && nviable < 32)
                viable[nviable++] = cand;
        }
    }
    // Written in the full form, its parameters' types pick exactly
    if (nviable > 1 && !closureNeedsSig(clo)) {
        INode **parmp;
        uint32_t cnt;
        for (nodesFor(clo->sig->parms, cnt, parmp))
            itypeTypeCheck(pstate, &((VarDclNode*)*parmp)->vtype);
        uint32_t kept = 0;
        for (uint32_t i = 0; i < nviable; ++i) {
            FnSigNode *callable = fnCallCallableParm(viable[i], firstparm + argi);
            int same = 1;
            for (j = 0; j < nclo && same; ++j)
                if (!itypeIsSame(iexpGetTypeDcl(nodesGet(clo->sig->parms, j)), iexpGetTypeDcl(nodesGet(callable->parms, j))))
                    same = 0;
            if (same)
                viable[kept++] = viable[i];
        }
        nviable = kept;
    }
    if (nviable == 1)
        return viable[0];
    if (nviable == 0) {
        errorMsgNode((INode*)clo, ErrorClosureOverload,
            "No overload of %s takes a closure of %u parameter%s here: one of them needs a callable parameter, taking that many parameters, at this position.",
            &written->namestr, nclo, nclo == 1 ? "" : "s");
        return NULL;
    }
    char names[300] = "";
    for (uint32_t i = 0; i < nviable; ++i) {
        size_t used = strlen(names);
        snprintf(names + used, sizeof(names) - used, "%s%s", i ? ", " : "", &viable[i]->namesym->namestr);
    }
    errorMsgNode((INode*)clo, ErrorClosureOverload,
        "This closure could be given to more than one overload of %s (%s). Write the parameter's types, as in 'fn (p: Vec3) { ... }', to say which.",
        &written->namestr, names);
    return NULL;
}

// Check the closure literals among a call's arguments, once the others are
// checked: each takes its signature from the parameter it fills in the
// generic's bound, or from the overload its parameter count and types pick.
// A closure given to a parameter taking a reference to the callable ('f &F')
// is lent as a temporary, as a borrow of it would be. Answers 0 once refused.
static int fnCallClosureArgs(TypeCheckState *pstate, FnCallNode *node, FnDclNode *gengeneric, INode *overloadset,
        uint32_t firstparm) {
    uint32_t argi = 0;
    INode **argsp;
    uint32_t cnt;
    for (nodesFor(node->args, cnt, argsp)) {
        if ((*argsp)->tag != ClosureTag) {
            ++argi;
            continue;
        }
        FnDclNode *pick = NULL;
        if (overloadset) {
            pick = fnCallClosureOverload(pstate, node, overloadset, firstparm, argi);
            if (pick == NULL) {
                *argsp = newErrorNode(*argsp);
                return 0;
            }
        }
        FnDclNode *generic = gengeneric ? gengeneric : (pick && pick->genericinfo ? pick : NULL);
        if (generic) {
            INode *refperm;
            Name *method = NULL;
            StructNode *filled = NULL;
            FnSigNode *sig = genericClosureSig(pstate, generic, node->args, firstparm, argi, &refperm);
            // A generator closure's type is its own, with nothing to take from the bound,
            // which it meets or not as any type does: only a lending parameter's borrow
            // is made for it
            int isgen = ((ClosureNode*)*argsp)->gen != NULL;
            // A parameter bound by a trait with one method: the literal fills that method
            if (sig == NULL) {
                INode *traitperm;
                StructNode *trait = genericParmTraitBound(generic, firstparm + argi, &traitperm);
                if (trait && isgen)
                    refperm = traitperm;
                else if (trait) {
                    uint32_t count;
                    sig = closureTraitSig(trait, &method, &count);
                    if (sig == NULL) {
                        fnCallClosureTraitRefused(*argsp, trait);
                        *argsp = newErrorNode(*argsp);
                        return 0;
                    }
                    refperm = traitperm;
                    filled = trait;
                }
            }
            if (refperm) {
                INode *lit = *argsp;
                *argsp = (INode*)newRefNodeFull(BorrowTag, lit, borrowRef, refperm, lit);
            }
            closureHint = sig;
            closureMethod = method;
            closureTrait = filled;
            inodeTypeCheck(pstate, argsp, unknownType);
            closureHint = NULL;
            closureMethod = NULL;
            closureTrait = NULL;
        }
        else if (pick) {
            FnSigNode *sig = (FnSigNode*)itypeGetTypeDcl(pick->vtype);
            fnCallCheckClosureArg(pstate, argsp, ((VarDclNode*)nodesGet(sig->parms, firstparm + argi))->vtype);
        }
        else
            inodeTypeCheck(pstate, argsp, unknownType);
        // A closure that failed leaves the call nothing to infer from: the cause is
        // reported, and the call is given up without a second report
        if (inodeIsError(*argsp) || ((*argsp)->tag == BorrowTag && inodeIsError(((RefNode*)*argsp)->vtexp))) {
            *argsp = newErrorNode(*argsp);
            return 0;
        }
        ++argi;
    }
    return 1;
}

// A field, a method or an index reached through a reference to a reference, to
// an owner of one, to a slice or to a virtual reference ('&&Pt', '&&&Pt',
// '&mut &Pt', '&Uni[&Pt]') reads through every reference but the last: the
// receiver becomes '*r', '**r', ... as though the dereferences were written, so
// everything after sees a receiver of one reference level. Only a '.name' or an
// index reads through, never an operator: the outer reference's own operators
// ('===') and the comparisons, which read through on their own terms, are the
// operator's to select first. A key and a lock-managed reference are left to
// the refusal each has, and a raw pointer is not read through.
//
// What the path permits is what the explicit dereferences would: 'r.x' is
// '(**r).x', so a borrow read out of another keeps its own permission. An owner
// reached through a step that cannot write lends only what that step lets
// (borrowOwnerLendRefused: a '&' lends only '&' of an owner), so the dereference
// that reaches it is typed with the permission of that step, and every use
// after it -- a field written, a method wanting 'self: &mut' -- is held to it.
static void fnCallReadThroughRefs(FnCallNode *node) {
    // An index place as a receiver is reached through its borrow (as at the
    // dispatch), before the levels below it are read through
    if (node->objfn && derefIsIndexPlace(node->objfn))
        node->objfn = ((StarNode*)node->objfn)->vtexp;
    if (!isExpNode(node->objfn) || (node->flags & FlagOperator))
        return;
    // A borrowed or ranged index has the borrow the parser put round its receiver
    // (borrowReassocIndex), which reads through on its own
    if (node->flags & FlagIndex ? (node->flags & (FlagBorrow | FlagRange)) != 0
                                : !(node->methfld && isNameUseNode(node->methfld)))
        return;
    INode *clamp = NULL;  // the permission of the first step that cannot write
    for (;;) {
        INode *type = iexpGetTypeDcl(node->objfn);
        if (type->tag != RefTag || lifeIsKey(type) || permIsLock(((RefNode*)type)->perm))
            return;
        RefNode *step = (RefNode*)type;
        RefNode *held = (RefNode*)itypeGetTypeDcl(step->vtexp);
        if (held->tag != RefTag && held->tag != ArrayRefTag && held->tag != VirtRefTag)
            return;
        // 'clone' takes '&Self': on a borrow of a read-only borrow, Self is that
        // inner borrow, which copies (core's Clone, genericTypeIs), so the call
        // stops at the outer level instead of reading through it
        if (node->methfld && isNameUseNode(node->methfld)
            && ((NameUseNode*)node->methfld)->namesym == cloneName
            && (node->args == NULL || node->args->used == 0)
            && refIsCopyBorrow((INode*)held))
            return;
        if (clamp == NULL && !(permGetFlags(step->perm) & MayWrite))
            clamp = step->perm;
        derefInject(&node->objfn);
        if (clamp && held->tag == RefTag && itypeGetTypeDcl(held->region) != borrowRef
            && !permIsLock(held->perm) && (permGetFlags(held->perm) & MayWrite)) {
            RefNode *seen = newRefNode(held->tag);
            *seen = *held;
            seen->perm = clamp;
            // A type of its own (the clamped permission), normalized like any
            // reference type: generation lays out an owning reference's block
            // and traces it by this record
            seen->typeinfo = typetblFind((INode*)seen, refTypeInfoAlloc);
            ((IExpNode*)node->objfn)->vtype = (INode*)seen;
        }
    }
}

// The type the argument at 'argi' (of 'nargs' written) is wanted as, when it is the
// same whichever candidate of 'set' takes the call: every candidate that could
// take this many arguments (the rest having defaults) is not generic and
// declares the same type for that parameter. NULL when they differ, when one is
// generic, or when none could. 'firstparm' is how many parameters the call's
// receiver fills, 1 for a method called on one. A single declaration is the
// easiest agreement.
INode *fnCallArgAgreed(INode *set, uint32_t firstparm, uint32_t argi, uint32_t nargs) {
    INode **candp;
    uint32_t ncand;
    if (set->tag != FnDclTag && set->tag != FnOverloadDclTag)
        return NULL;
    fnCallDemandCandidates(set);
    if (set->tag == FnDclTag) {
        candp = &set;
        ncand = 1;
    }
    else {
        candp = &nodesGet(((FnOverloadDclNode*)set)->overloads, 0);
        ncand = ((FnOverloadDclNode*)set)->overloads->used;
    }
    INode *agreed = NULL;
    while (ncand--) {
        FnDclNode *cand = (FnDclNode*)*candp++;
        if (cand->genericinfo)
            return NULL;
        if (cand->vtype == NULL)
            return NULL;
        FnSigNode *sig = (FnSigNode*)itypeGetTypeDcl(cand->vtype);
        if (sig->tag != FnSigTag)
            return NULL;
        uint32_t wanted = firstparm + nargs;
        if (sig->parms->used < wanted)
            continue;
        uint32_t k;
        for (k = wanted; k < sig->parms->used; ++k)
            if (((VarDclNode*)nodesGet(sig->parms, k))->value == NULL)
                break;
        if (k < sig->parms->used)
            continue;
        INode *ptype = ((VarDclNode*)nodesGet(sig->parms, firstparm + argi))->vtype;
        if (ptype == NULL)
            return NULL;
        // A text receiver's '<-' takes a text, and a value of any other type goes in
        // by its own toText: the text is no type to expect of the value
        if (firstparm == 1 && sig->parms->used > 0 && textIsReceiver(((VarDclNode*)nodesGet(sig->parms, 0))->vtype))
            return NULL;
        if (agreed == NULL)
            agreed = ptype;
        else if (!itypeIsSame(agreed, ptype))
            return NULL;
    }
    return agreed;
}

// The variant a name use names, generic or not, or NULL. A variant is a struct
// written inside an enum (or tagged trait), so it has the base it belongs to.
static StructNode *fnCallVariantNamed(INode *node) {
    if (node == NULL || !isNameUseNode(node))
        return NULL;
    INode *dcl = nameUseGetDcl((NameUseNode*)node);
    if (dcl == NULL || dcl->tag != StructTag || (dcl->flags & (EnumType | TraitType)))
        return NULL;
    return ((StructNode*)dcl)->basetrait != NULL && (dcl->flags & HasTagField) ? (StructNode*)dcl : NULL;
}

// Does this name an empty variant: one that is made with no values, holding
// nothing beyond its tag or only fields that have defaults?
static int fnCallIsEmptyVariantName(INode *node) {
    StructNode *variant = fnCallVariantNamed(node);
    if (variant == NULL)
        return 0;
    // The fields its enum has in common are spliced into a variant only when the
    // enum is resolved, which name resolution of a use may not wait for, so they
    // are asked of the enum as well
    INode *owner = inodeGetOwner((INode*)variant);
    StructNode *base = owner != NULL && owner->tag == StructTag && (owner->flags & EnumType) ? (StructNode*)owner : NULL;
    INode **fldp;
    uint32_t cnt;
    for (nodelistFor(&variant->fields, cnt, fldp))
        if (!((*fldp)->flags & (IsTagField | IsMixin)) && ((FieldDclNode*)*fldp)->value == NULL)
            return 0;
    if (base != NULL)
        for (nodelistFor(&base->fields, cnt, fldp))
            if (!((*fldp)->flags & (IsTagField | IsMixin)) && ((FieldDclNode*)*fldp)->value == NULL)
                return 0;
    return 1;
}

// An argument that type check may give its type from where it goes: a call, which
// an empty variant's bare name is by then (fnCallVariantTermNameRes)
static int fnCallArgMayInfer(INode *arg) {
    return arg->tag == FnCallTag;
}

// An argument whose value has branches or a body, typed branch by branch from where it goes:
// an 'if', a 'match' or a block, but not the block a '?' is parsed to, whose value is its operand's
// and is no branch to type
static int fnCallArgBranches(INode *arg) {
    return arg->tag == IfTag || (arg->tag == BlockTag && !(arg->flags & FlagPropagate));
}

// A number operator that wants both operands the one number type: a sum, difference,
// product, quotient or remainder, or an ordering comparison, three-way included
static int fnCallIsNumericOp(Name *op) {
    return op == plusName || op == minusName || op == multName || op == divName || op == remName
        || op == ltName || op == leName || op == gtName || op == geName || op == threeWayName;
}

// The number type of an operand, when it is a plain number (not a pointer or a reference
// to one, nor a bool or a char), else NULL
static INode *fnCallOperandNumber(INode *operand) {
    if (!isExpNode(operand) || inodeIsError(operand) || litIsUntypedNumber(operand))
        return NULL;
    INode *type = iexpGetTypeDcl(operand);
    if ((type->tag == IntNbrTag || type->tag == UintNbrTag || type->tag == FloatNbrTag)
        && type != (INode*)boolType && type != (INode*)charType)
        return type;
    return NULL;
}

// A variant of a generic enum constructed with its type arguments left to be
// inferred ('Some(5)', 'None', 'Some(None)'): what the generic it is given to
// wants of it may fix them ('Some(5)' wanted as an 'Option[i64]' holds an i64).
// Such an argument is checked after the others, wanted as the type its parameter
// has by then (genericFnArgExpect). Only a construction, never a function call:
// the order a call's arguments are checked in is what narrowing sees
// (narrowCallMade).
static int fnCallArgIsCtor(INode *arg) {
    if (arg->tag == NamedValTag)
        arg = ((NamedValNode*)arg)->val;
    if (arg->tag != FnCallTag)
        return 0;
    FnCallNode *call = (FnCallNode*)arg;
    if (call->methfld != NULL || (call->flags & FlagOperator))
        return 0;
    StructNode *variant = fnCallVariantNamed(call->objfn);
    return variant != NULL && variant->genericinfo != NULL;
}

// A variant of a non-generic enum constructed, 'Fault.SoldOut' or 'Fault.Short(g(a))',
// given to a generic ('Err(Fault.SoldOut)'). It types the same wherever it is checked,
// so it is checked in its place in the order whatever calls are among its values
// (narrowing sees check order, narrowCallMade). It names no type parameter of its own,
// so where it goes may say it is the enum, 'Fault': once the other arguments are
// checked it is coerced to that, as a variant passed to an enum parameter is.
static int fnCallArgIsPlainVariant(INode *arg) {
    if (arg->tag == NamedValTag)
        arg = ((NamedValNode*)arg)->val;
    if (arg->tag != FnCallTag)
        return 0;
    FnCallNode *call = (FnCallNode*)arg;
    if (call->methfld != NULL || (call->flags & FlagOperator))
        return 0;
    StructNode *variant = fnCallVariantNamed(call->objfn);
    return variant != NULL && variant->genericinfo == NULL;
}

// Is this a construction only where it goes can type: a variant of a generic enum
// that has a type parameter none of its values names, with its type arguments not
// written ('None'), or one holding such a construction ('Some(None)')? As the
// receiver of '==', it is typed as the other side is.
static int fnCallArgNeedsExpected(INode *arg) {
    if (arg->tag == NamedValTag)
        arg = ((NamedValNode*)arg)->val;
    if (arg->tag != FnCallTag)
        return 0;
    FnCallNode *call = (FnCallNode*)arg;
    if (call->methfld != NULL || (call->flags & FlagOperator))
        return 0;
    StructNode *variant = fnCallVariantNamed(call->objfn);
    if (variant == NULL || variant->genericinfo == NULL)
        return 0;
    if (genericVariantParmUnnamed(variant))
        return 1;
    INode **argp;
    uint32_t cnt;
    if (call->args)
        for (nodesFor(call->args, cnt, argp))
            if (fnCallArgNeedsExpected(*argp))
                return 1;
    return 0;
}

// A name that stands as a value term (the parser's mark) and names an empty
// variant, 'Lamp.Red' or 'None', or names one with its type arguments, 'None[i32]',
// is that variant constructed. It is built here as the literal the variant was
// once written as, 'Lamp.Red[]', 'None[i32][]', marked as written the new way, and
// type check treats it as it did that, a generic variant taking its type arguments
// from where it goes as every generic does. This is name resolution's, not type
// check's, so that every pass that asks of a node whether it is an expression, a
// block's last statement or a function's, finds the call it always found.
void fnCallVariantTermNameRes(NameResState *pstate, INode **nodep) {
    INode *term = *nodep;
    int construct = 0;
    if (term->tag == NameUseTag) {
        term->flags &= ~FlagValueTermName;
        construct = fnCallIsEmptyVariantName(term);
    }
    else if (term->tag == FnCallTag) {
        FnCallNode *index = (FnCallNode*)term;
        index->flags &= ~FlagValueTermCall;
        // An empty variant holds no values, so what stands in brackets after its name is its type arguments
        construct = (index->flags & FlagIndex) && index->methfld == NULL && index->args != NULL
            && index->args->used > 0 && fnCallIsEmptyVariantName(index->objfn);
    }
    if (!construct)
        return;
    FnCallNode *lit = newFnCallNode(term, 0);
    inodeLexCopy((INode*)lit, term);
    lit->args = newNodes(1);
    lit->flags |= FlagIndex | FlagCtorParen;
    *nodep = (INode*)lit;
}

// The enum a variant belongs to, for its methods. What its 'basetrait' names is bound
// only when the module that declares the enum is name resolved, which for an enum
// imported from another package is after the module using it (a qualified
// 'q.Lamp.Red.get()' asks here first), so the declaration it was written inside is
// the answer until then.
static StructNode *fnCallVariantEnum(StructNode *variant) {
    INode *base = variant->basetrait;
    if (base != NULL && base->tag == FnCallTag)
        base = ((FnCallNode*)base)->objfn;
    if (base != NULL && isNameUseNode(base) && nameUseGetDcl((NameUseNode*)base) == NULL) {
        INode *owner = inodeGetOwner((INode*)variant);
        return owner != NULL && owner->tag == StructTag && (owner->flags & EnumType) ? (StructNode*)owner : NULL;
    }
    return structBaseTraitDcl(variant);
}

// Is this the construction of an Option's or a Result's variant that has a type
// parameter none of its own values names, 'None', 'Ok(v)', 'Err(e)', with no
// type arguments written? Its enum's name if so, else NULL. A branch of an 'if'
// or 'match' that is one takes its type from a sibling branch (ifTypeCheck).
Name *fnCallOpenVariantFamily(INode *node) {
    if (node->tag != FnCallTag)
        return NULL;
    FnCallNode *call = (FnCallNode*)node;
    if (call->methfld != NULL || (call->flags & FlagOperator))
        return NULL;
    StructNode *variant = fnCallVariantNamed(call->objfn);
    if (variant == NULL || variant->genericinfo == NULL || !genericVariantParmUnnamed(variant))
        return NULL;
    StructNode *base = fnCallVariantEnum(variant);
    if (base == NULL || (base->namesym != optionName && base->namesym != resultName))
        return NULL;
    return base->namesym;
}

// A method called through an empty variant's name, 'Lamp.Red.get()', 'Red.get()' after
// a 'use', 'Pending.Waiting[i64].key()', is called on that variant constructed, as if it were
// written '(Lamp.Red).get()': the name alone is the value (fnCallVariantTermNameRes),
// and a '.' after a value reaches its methods. Without this the variant's name is a
// namespace and the call a path through it, to a function whose 'self' is then missing.
// The receiver is wrapped in the literal the construction is. Left alone: a function
// with no 'self' (a static is the path's), a name the variant does not declare, and
// a variant that holds values, which is no value by its name alone.
static void fnCallVariantReceiver(FnCallNode *node) {
    INode *name = node->objfn;
    // A generic variant with its type arguments written: 'None[i32]' before the '.'
    if (name->tag == FnCallTag && (name->flags & FlagIndex) && ((FnCallNode*)name)->methfld == NULL
        && !(name->flags & FlagRange) && ((FnCallNode*)name)->args != NULL
        && ((FnCallNode*)name)->args->used > 0)
        name = ((FnCallNode*)name)->objfn;
    if (!fnCallIsEmptyVariantName(name))
        return;
    StructNode *variant = fnCallVariantNamed(name);
    Name *methname = ((NameUseNode*)node->methfld)->namesym;
    INode *member = namespaceFind(&variant->namespace, methname);
    // A generic variant has no methods of its own until it is an instance: the enum it
    // belongs to has them
    StructNode *base = member == NULL ? fnCallVariantEnum(variant) : NULL;
    if (base != NULL)
        member = namespaceFind(&base->namespace, methname);
    if (member == NULL || !fnCallNamesTemplateMethod(member, 1))
        return;
    FnCallNode *lit = newFnCallNode(node->objfn, 0);
    inodeLexCopy((INode*)lit, node->objfn);
    lit->args = newNodes(1);
    lit->flags |= FlagIndex | FlagCtorParen;
    node->objfn = (INode*)lit;
}

// A call whose callee is a variant, 'Some(5)' or, with its type arguments written,
// 'Some[i32](5)', is that variant's construction: the literal it was once written
// as, 'Some[5]', marked as written the new way. Answers 1 when the call is done with
// (an error reported), 0 to go on checking it, a construction or not.
static int fnCallVariantCall(TypeCheckState *pstate, FnCallNode *node) {
    INode *callee = node->objfn;
    // The type arguments first: 'Some[i32]' is the variant's instance
    if (callee->tag == FnCallTag && (callee->flags & FlagIndex) && ((FnCallNode*)callee)->methfld == NULL
        && !(callee->flags & FlagRange) && ((FnCallNode*)callee)->args != NULL
        && fnCallVariantNamed(((FnCallNode*)callee)->objfn)) {
        inodeTypeCheckAny(pstate, &node->objfn);
        if (inodeIsError(node->objfn)) {
            node->vtype = errorType;
            return 1;
        }
        callee = node->objfn;
    }
    StructNode *variant = fnCallVariantNamed(callee);
    if (variant == NULL)
        return 0;
    if (node->args->used == 0 && !structVariantCarriesFields(variant)) {
        errorMsgNode((INode*)node, ErrorVariantEmptyCall,
            "%s is an empty variant, which is constructed by its name alone: write %s, without parentheses.",
            &variant->namesym->namestr, &variant->namesym->namestr);
        node->vtype = errorType;
        return 1;
    }
    node->flags |= FlagIndex | FlagCtorParen;
    return 0;
}

// Perform type check on function/method call node
// This should only be run once on a node, as it mutably lowers the node to another form:
// - If a generic/macro, it instantiates, then type checks instantiated nodes
// - If a type literal, it dispatches it to typelit for handlings
// - If a field access, it turns it into a FldAccess node
// - If an array index, it turns it into an ArrIndex node
// - A method call is resolved by lookup and lowered to a function call
// - A function call coerces and injects arguments as needed
// 'expectType' is what the value is wanted as; a generic named in the call takes the type
// arguments its values leave unsaid from it, so it is known to the lowering of this node
// alone (fnCallExpectFor) and the checks of the arguments, which run inside, put it back.
static void fnCallTypeCheckNode(TypeCheckState *pstate, FnCallNode **nodep, INode *expectType);

// A plain index, 'x[i]', lowered to a call of the type's '[]' that lends a
// borrow, is the place that borrow reaches, '*x.`[]`(i)', as an array's element
// is (Rust's 'Index': 'a[i]' is '*a.index(i)'): read, it copies; a non-copyable
// element is not moved out of it (flowMoveSource); '&x[i]' is the borrow
// (fnCallImplicitName). An index in set position took '&[]' (FlagBorrow) and is
// stored through where it is written; a '[]' returning a value is a value.
static void fnCallIndexPlace(INode **nodep) {
    FnCallNode *call = (FnCallNode*)*nodep;
    if (call->tag != FnCallTag || !(call->flags & FlagIndex) || (call->flags & FlagBorrow)
        || !isNameUseNode(call->objfn) || call->vtype == NULL || call->vtype == errorType)
        return;
    INode *rettype = iexpGetTypeDcl((INode*)call);
    if (rettype->tag != RefTag || itypeGetTypeDcl(((RefNode*)rettype)->region) != borrowRef)
        return;
    if (derefInject(nodep))
        (*nodep)->flags |= FlagIndexPlace;
}

// An '&imm x[i]' lowered to a call of the type's '[]', whose borrow is read-only ('&Item'): the
// borrow is of an element of an 'imm' collection (its receiver '&imm x' was accepted), so it is
// given '&imm Item'. Whether the element is the collection's own, which only a '[]' that lends
// its own block's storage is, is for flow to answer (flowImmIndexCheck: the call's result is
// 'imm' where its signature says only 'ro')
static void fnCallImmIndexRetype(FnCallNode *call) {
    if (call->tag != FnCallTag || !(call->flags & FlagIndex) || call->vtype == NULL || call->vtype == errorType
            || !isNameUseNode(call->objfn))
        return;
    INode *fn = ((NameUseNode*)call->objfn)->dclnode;
    if (fn == NULL || fn->tag != FnDclTag)
        return;
    INode *rettype = iexpGetTypeDcl((INode*)call);
    if (rettype->tag != RefTag || itypeGetTypeDcl(((RefNode*)rettype)->region) != (INode*)borrowRef
            || (permGetFlags(((RefNode*)rettype)->perm) & MayWrite)
            || itypeGetTypeDcl(((RefNode*)rettype)->perm) == (INode*)immPerm)
        return;
    RefNode *old = (RefNode*)rettype;
    RefNode *imm = newRefNodeFull(RefTag, (INode*)call, old->region, newPermUseNode(immPerm), old->vtexp);
    imm->scope = old->scope;
    imm->lifename = old->lifename;
    imm->bound = old->bound;
    imm->marks = old->marks;
    call->vtype = (INode*)imm;
}

void fnCallTypeCheck(TypeCheckState *pstate, FnCallNode **nodep, INode *expectType) {
    FnCallNode *savednode = fnCallExpectNode;
    INode *savedtype = fnCallExpectType;
    fnCallExpectNode = *nodep;
    fnCallExpectType = expectType;
    int savedstated = genericExpectStated;
    genericExpectStated = expectType != NULL && expectType == genericStatedType;
    int plainindex = ((*nodep)->flags & FlagIndex) && (*nodep)->methfld == NULL
        && !((*nodep)->flags & (FlagBorrow | FlagRange));
    int immindex = fnCallImmIndex(*nodep);
    RefNode *savedimmrecv = borrowImmIndexRecv;
    if (immindex)
        borrowImmIndexRecv = (RefNode*)(*nodep)->objfn;
    fnCallTypeCheckNode(pstate, nodep, expectType);
    borrowImmIndexRecv = savedimmrecv;
    fnCallExpectNode = savednode;
    fnCallExpectType = savedtype;
    genericExpectStated = savedstated;
    if (plainindex)
        fnCallIndexPlace((INode**)nodep);
    if (immindex)
        fnCallImmIndexRetype((FnCallNode*)*nodep);
    // A call may store another variant over an enum reached through a reference others
    // may share (narrow.h). A field, an element and a number's operator cannot.
    INode *done = *(INode**)nodep;
    if (done && done->tag == FnCallTag && !(done->flags & FlagIndex)) {
        // (an operator on numbers: every operand is one)
        int scalars = (done->flags & FlagOperator) != 0;
        FnCallNode *call = (FnCallNode*)done;
        INode **argp;
        uint32_t cnt;
        if (scalars && call->args) {
            for (nodesFor(call->args, cnt, argp)) {
                INode *argtype = isExpNode(*argp) ? iexpGetTypeDcl(*argp) : NULL;
                if (argtype == NULL || !(isNbr(argtype) || argtype == (INode*)boolType))
                    scalars = 0;
            }
        }
        if (!scalars)
            narrowCallMade(done);
    }
}

// The macro method a type's member by an operator's name is, or NULL: a function,
// a field or nothing. A macro a type holds by folding is reached through its alias.
static MacroDclNode *fnCallMemberMacro(INode *found) {
    INode *member = found && found->tag == AliasDclTag ? aliasDclResolve(found) : found;
    return member && member->tag == MacroDclTag && (member->flags & FlagMethFld) ? (MacroDclNode*)member : NULL;
}

// Expand the macro method an operator reached, its receiver standing in for
// 'self' and its operands for the parameters after it, as 'x.m(y)' expands a
// macro method named on a receiver (macroMethodTypeCheck). An operator has as
// many operands as it is written with, so a macro declaring another number of
// parameters after 'self' is refused here, naming the operator.
static void fnCallOperatorExpand(TypeCheckState *pstate, FnCallNode **nodep, MacroDclNode *macro, int folded,
        StructNode *rcvtype, Name *name) {
    FnCallNode *node = *nodep;
    uint32_t operands = node->args ? node->args->used : 0;
    uint32_t parms = macro->parms ? macro->parms->used - 1 : 0;
    // A set's candidates each declare their own count: the selection judges them
    if (operands != parms && macro->more == NULL) {
        errorMsgNode((INode*)node, ErrorArgCount,
            "`%s` is written here with %u operand%s besides its receiver, and %s's macro method `%s` declares %u parameter%s after self.",
            &name->namestr, operands, operands == 1 ? "" : "s", &rcvtype->namesym->namestr,
            &macro->namesym->namestr, parms, parms == 1 ? "" : "s");
        *((INode**)nodep) = newErrorNode((INode*)node);
        return;
    }
    // A folded macro method expands with the field it was folded through as
    // its self, as a folded method runs with it
    if (folded)
        structFoldReceiver(pstate, rcvtype, name, &node->objfn, (INode*)node);
    macroMethodTypeCheck(pstate, nodep, macro, NULL);
}

// 'x += y' where the type declares no '+=' and its '+' is a macro method: the
// rewrite fnCallOpAssgn makes for a '+' that is a function, '{let tmp = &mut x;
// *tmp = *tmp + y}', with the '+' expanded. The sum is stored back, so it must
// be what the place holds.
static void fnCallOpAssgnMacro(TypeCheckState *pstate, FnCallNode **nodep, MacroDclNode *macro, int folded,
        StructNode *rcvtype, Name *basesym) {
    FnCallNode *callnode = *nodep;
    Name *opsym = ((NameUseNode*)callnode->methfld)->namesym;
    // 'x += await f()' made first: a function '+' has its operand taken out into a
    // local before the seam (fnCallOpAssgn), which an expansion, with the operand
    // substituted where the body uses it, cannot do. Refused rather than cut wrongly.
    if (callnode->args && callnode->args->used == 1 && awaitWithin(nodesGet(callnode->args, 0))) {
        errorMsgNode(nodesGet(callnode->args, 0), ErrorMacroAwait,
            "`%s` through %s's macro method `%s` cannot take an `await` in its operand yet: the operand is substituted into the macro's body, where the wait cannot be cut. Await into a local first, `let v = await ...; x %s v`.",
            &opsym->namestr, &rcvtype->namesym->namestr, &basesym->namestr, &opsym->namestr);
        *((INode**)nodep) = newErrorNode((INode*)callnode);
        return;
    }
    INode *objtype = iexpGetTypeDcl(callnode->objfn);
    if (objtype->tag != RefTag)
        borrowMutRef(&callnode->objfn, objtype, newPermUseNode(mutPerm));
    // A receiver that is a reference which moves, written so or left by
    // borrowing '*x', is lent, not moved into 'tmp'
    borrowOpAssgnReferent(&callnode->objfn);
    VarDclNode *tmpvar = newVarDclFull(tempName, VarDclTag, ((IExpNode*)callnode->objfn)->vtype, (INode*)immPerm, callnode->objfn);
    inodeLexCopy((INode*)tmpvar, (INode*)callnode);
    // Built checked, as its initializer is: the expansion's 'self' is a use of
    // it, and checking that use must not check the declaration again
    tmpvar->flags |= TypeChecked;
    NameUseNode *tmpname = newNameUseNode(tempName);
    tmpname->vtype = tmpvar->vtype;
    tmpname->dclnode = (INode *)tmpvar;
    inodeLexCopy((INode*)tmpname, (INode*)callnode);
    INode *derefvar = (INode *)tmpname;
    derefInject(&derefvar);
    inodeLexCopy(derefvar, (INode*)callnode);
    callnode->objfn = derefvar;
    ((NameUseNode*)callnode->methfld)->namesym = basesym;
    callnode->flags &= ~(FlagOpAssgn | FlagLvalOp);
    INode *sum = (INode*)callnode;
    fnCallOperatorExpand(pstate, (FnCallNode**)&sum, macro, folded, rcvtype, basesym);
    if (inodeIsError(sum) || !isExpNode(sum) || ((IExpNode*)sum)->vtype == errorType) {
        *((INode**)nodep) = sum;
        return;
    }
    INode *dereflval = (INode *)tmpname;
    derefInject(&dereflval);
    inodeLexCopy(dereflval, (INode*)callnode);
    if (!iexpCoerce(&sum, ((IExpNode*)dereflval)->vtype)) {
        errorMsgNode((INode*)callnode, ErrorInvType,
            "`%s` stores what %s's macro method `%s` gives back into the place it changes, and `%s` gives %s, not the place's %s.",
            &opsym->namestr, &rcvtype->namesym->namestr, &basesym->namestr, &basesym->namestr,
            itypeName(((IExpNode*)sum)->vtype), itypeName(((IExpNode*)dereflval)->vtype));
        *((INode**)nodep) = newErrorNode((INode*)callnode);
        return;
    }
    AssignNode *tmpassgn = newAssignNode(NormalAssign, dereflval, sum);
    inodeLexCopy((INode*)tmpassgn, (INode*)callnode);
    BlockNode *blk = newBlockNode();
    inodeLexCopy((INode*)blk, (INode*)callnode);
    blk->vtype = ((IExpNode*)sum)->vtype;
    blk->flags |= FlagKeepTemps | FlagOpAssgnBlk;
    nodesAdd(&blk->stmts, (INode*)tmpvar);
    nodesAdd(&blk->stmts, (INode*)tmpassgn);
    *((INode**)nodep) = (INode*)blk;
}

// An operator whose method is a macro method of its receiver's type expands
// that macro. The receiver is checked first, so the operands stay unchecked
// until they are substituted, as a macro's arguments must. The method is the
// one the operator reaches: its own name ('+', '<', '-x', '++', '+=', '<-',
// 'x[i]'), or, where the type declares none by that name, the method the
// operator is lowered through when that is a function -- '==' for '!='
// (fnCallNeFromEq), '+' for '+=' (fnCallOpAssgn). Only an operator whose name,
// or the name it is lowered through, some type declares a macro method by
// (macroMethodNamed) is checked receiver first, so where no type does every
// operator is checked as it always was. A receiver that its operand types,
// 'None == x' or '(if c {1.} else {2.}) * x', a literal, or a name that is not
// a value's, is left to the order it has. A pointer's operators are the
// pointer's own, so they reach no macro.
// Answers 1 where the operator expanded, or was refused; 0 to go on with it as a
// call, with '*checked' set where its receiver has been checked.
static int fnCallOperatorMacro(TypeCheckState *pstate, FnCallNode **nodep, int *checked) {
    FnCallNode *node = *nodep;
    Name *opname = NULL;
    if ((node->flags & FlagOperator) && node->methfld && isNameUseNode(node->methfld))
        opname = ((NameUseNode*)node->methfld)->namesym;
    else if (node->methfld == NULL && (node->flags & FlagIndex)
        && !(node->flags & (FlagBorrow | FlagRange | FlagCtorParen | FlagNew)) && !fnCallIsSetIndex(node))
        opname = indexName;
    if (opname == NULL || node->objfn == NULL)
        return 0;
    Name *basesym = (node->flags & FlagOpAssgn) ? fnCallOpEqMethod(opname) : NULL;
    if (!macroMethodNamed(opname) && !(basesym && macroMethodNamed(basesym))
        && !(opname == neName && macroMethodNamed(eqName)))
        return 0;
    INode *rcv = node->objfn;
    if (rcv->tag == IfTag || rcv->tag == ULitTag || rcv->tag == FLitTag || rcv->tag == StringLitTag
        || rcv->tag == NullLitTag || rcv->tag == NilLitTag || rcv->tag == NamedValTag
        || fnCallArgNeedsExpected(rcv))
        return 0;
    // A bare field name inside a method is 'self.field', which checking it makes
    // of it: the operator is the field's, as it is written through 'self'
    int barefield = isNameUseNode(rcv) && nameUseNames(rcv, FieldDclTag)
        && (nameUseGetDcl((NameUseNode*)rcv)->flags & FlagMethFld) && !(rcv->flags & FlagQualified);
    if (isNameUseNode(rcv) && !nameUseNames(rcv, VarDclTag) && !nameUseNames(rcv, ConstDclTag) && !barefield)
        return 0;
    // An index's receiver is a value's name or a member of one: 'x[i]', 'p.items[i]'
    if (opname == indexName && !isNameUseNode(rcv)
        && !(rcv->tag == FnCallTag && ((FnCallNode*)rcv)->methfld != NULL && !(rcv->flags & FlagIndex)))
        return 0;

    inodeTypeCheckAny(pstate, &node->objfn);
    *checked = 1;
    if (inodeIsError(node->objfn) || !isExpNode(node->objfn))
        return 0;
    INode *rcvtype = iexpGetTypeDcl(node->objfn);
    if (rcvtype->tag == RefTag)
        rcvtype = itypeGetTypeDcl(((RefNode*)rcvtype)->vtexp);
    if (rcvtype->tag != StructTag)
        return 0;
    StructNode *strtype = (StructNode*)rcvtype;

    INode *found = iNsTypeFindFnField((INsTypeNode*)rcvtype, opname);
    MacroDclNode *macro = fnCallMemberMacro(found);
    if (macro) {
        fnCallOperatorExpand(pstate, nodep, macro, found->tag == AliasDclTag, strtype, opname);
        return 1;
    }
    if (found != NULL)
        return 0;

    // 'a != b' where the type declares no '!=' is 'not (a == b)'
    if (opname == neName) {
        INode *eq = iNsTypeFindFnField((INsTypeNode*)rcvtype, eqName);
        macro = fnCallMemberMacro(eq);
        if (macro == NULL)
            return 0;
        ((NameUseNode*)node->methfld)->namesym = eqName;
        LogicNode *derivedne = newLogicNode(NotLogicTag);
        inodeLexCopy((INode*)derivedne, (INode*)node);
        derivedne->lexp = (INode*)node;
        *((INode**)nodep) = (INode*)derivedne;
        fnCallOperatorExpand(pstate, (FnCallNode**)&derivedne->lexp, macro, eq->tag == AliasDclTag, strtype, eqName);
        if (inodeIsError(derivedne->lexp) || !isExpNode(derivedne->lexp)
            || ((IExpNode*)derivedne->lexp)->vtype == errorType)
            derivedne->vtype = errorType;
        else if (!iexpCoerceCondition(pstate, &derivedne->lexp))
            errorMsgNode(derivedne->lexp, ErrorInvType, "Conditional expression must be coercible to boolean value.");
        return 1;
    }

    // 'x += y' where the type declares no '+=': through its '+'
    if (basesym) {
        INode *base = iNsTypeFindFnField((INsTypeNode*)rcvtype, basesym);
        macro = fnCallMemberMacro(base);
        if (macro == NULL)
            return 0;
        fnCallOpAssgnMacro(pstate, nodep, macro, base->tag == AliasDclTag, strtype, basesym);
        return 1;
    }
    return 0;
}

// '||' and '&&' are methods of the left operand's type. A bool's are the primitives declared
// on bool (corenumber.c), whose body is the logic node itself: answer 0 and the node goes on
// as it always has. Any other type needs the method: a macro method expands in the node's
// place, the left operand standing for 'self' and the right for the parameter after it, as
// for any operator macro; a function method is called, the right operand evaluated first as
// for any call. A type with neither is refused (ErrorNoLogicMethod).
int fnCallLogicMethod(TypeCheckState *pstate, LogicNode **nodep) {
    LogicNode *node = *nodep;
    INode *left = node->lexp;
    if (inodeIsError(left) || !isExpNode(left))
        return 0;
    INode *lefttype = iexpGetTypeDcl(left);
    // A left operand that failed to check has been reported
    if (lefttype == errorType || lefttype == unknownType || lefttype == noCareType)
        return 0;
    if (lefttype->tag == RefTag)
        lefttype = itypeGetTypeDcl(((RefNode*)lefttype)->vtexp);
    if (lefttype == (INode*)boolType)
        return 0;
    Name *opname = node->tag == AndLogicTag ? logicAndName : logicOrName;
    INode *found = NULL;
    if (lefttype->tag == PtrTag)
        found = iNsTypeFindFnField(ptrType, opname);
    else if (isMethodType(lefttype)) {
        found = iNsTypeFindFnField((INsTypeNode*)lefttype, opname);
        // A value of a variant reaches the methods of its enum
        StructNode *enumdcl;
        if (found == NULL && (enumdcl = structVariantEnum(lefttype)) != NULL)
            found = iNsTypeFindFnField((INsTypeNode*)enumdcl, opname);
    }
    INode *member = found && found->tag == AliasDclTag ? aliasDclResolve(found) : found;
    if (member == NULL) {
        const char *spelled = itypeName(iexpGetTypeDcl(left));
        errorMsgNode(left, ErrorNoLogicMethod,
            "`%s` is a method of its left operand's type, and %s declares none. bool, Option and Result have `||` and `&&`; test this value first, as in `n != 0 && ...`, `p != null || ...` or `x is Some && ...`.",
            &opname->namestr, spelled);
        *((INode**)nodep) = newErrorNode((INode*)node);
        return 1;
    }
    // A bool's primitive: the logic node is its body
    if (member->tag == FnDclTag && ((FnDclNode*)member)->value && ((FnDclNode*)member)->value->tag == IntrinsicTag
        && (((IntrinsicNode*)((FnDclNode*)member)->value)->intrinsicFn == LogicAndIntrinsic
            || ((IntrinsicNode*)((FnDclNode*)member)->value)->intrinsicFn == LogicOrIntrinsic))
        return 0;
    // The right operand of a macro method is substituted into the body, where a wait cannot be cut
    MacroDclNode *macro = fnCallMemberMacro(found);
    if (macro && awaitWithin(node->rexp)) {
        errorMsgNode(node->rexp, ErrorMacroAwait,
            "`%s` through %s's macro method cannot take an `await` in its right operand yet: the operand is substituted into the macro's body, where the wait cannot be cut. Await into a local first, `let v = await ...; x %s v`.",
            &opname->namestr, itypeName(lefttype), &opname->namestr);
        *((INode**)nodep) = newErrorNode((INode*)node);
        return 1;
    }
    // The left operand is checked, and a checked tree is not checked again (a call in it is
    // already lowered). It is held in a variable, once, and the method is used on that:
    // '{let tmp = left; tmp.||(right)}'. The right operand is not checked, and so a macro's
    // 'lazy' parameter takes it whole
    VarDclNode *tmpvar = newVarDclFull(tempName, VarDclTag, ((IExpNode*)left)->vtype, (INode*)immPerm, left);
    inodeLexCopy((INode*)tmpvar, (INode*)node);
    tmpvar->flags |= TypeChecked;
    tmpvar->scope = (uint16_t)(pstate->scope + 1);
    NameUseNode *tmpname = newNameUseNode(tempName);
    tmpname->vtype = tmpvar->vtype;
    tmpname->dclnode = (INode*)tmpvar;
    inodeLexCopy((INode*)tmpname, (INode*)node);
    FnCallNode *call = newFnCallOpnameLower((INode*)node, (INode*)tmpname, opname, 1);
    nodesAdd(&call->args, node->rexp);
    INode *callnode = (INode*)call;
    // The block the variable is held in is a level in
    ++pstate->scope;
    if (macro) {
        StructNode *strtype = (StructNode*)lefttype;
        if (strtype->tag != StructTag) {
            StructNode *enumdcl = structVariantEnum(lefttype);
            strtype = enumdcl ? enumdcl : strtype;
        }
        fnCallOperatorExpand(pstate, (FnCallNode**)&callnode, macro, found->tag == AliasDclTag, strtype, opname);
    }
    // A function method: an ordinary call
    else
        inodeTypeCheckAny(pstate, &callnode);
    --pstate->scope;
    if (inodeIsError(callnode) || !isExpNode(callnode)) {
        *((INode**)nodep) = callnode;
        return 1;
    }
    BlockNode *blk = newBlockNode();
    inodeLexCopy((INode*)blk, (INode*)node);
    blk->vtype = ((IExpNode*)callnode)->vtype;
    blk->flags |= FlagKeepTemps;
    nodesAdd(&blk->stmts, (INode*)tmpvar);
    nodesAdd(&blk->stmts, callnode);
    *((INode**)nodep) = (INode*)blk;
    return 1;
}

// 'x.clone()' on a Copy type that declares no 'clone' of its own is the value:
// every Copy type is core's Clone by the compiler's grant (genericTypeIs), and
// this is the method it grants. The call becomes the receiver, read through its
// borrow when it is one, so a copy is made as any read of a Copy value makes it.
// A type that has a 'clone' (written, derived, or core's for Option) keeps it, and
// a type that moves and has none is not asked: the call is refused as any missing
// method is. Answers 1 when the node was replaced.
static int fnCallCloneCopy(FnCallNode **nodep) {
    FnCallNode *node = *nodep;
    if (node->methfld == NULL || !isNameUseNode(node->methfld)
        || ((NameUseNode*)node->methfld)->namesym != cloneName
        || node->args == NULL || node->args->used != 0
        || (node->flags & (FlagIndex | FlagLvalOp | FlagOperator | FlagBorrow | FlagRange)))
        return 0;
    INode *recvtype = iexpGetTypeDcl(node->objfn);
    INode *valtype = recvtype;
    if (recvtype->tag == RefTag) {
        if (itypeGetTypeDcl(((RefNode*)recvtype)->region) != borrowRef)
            return 0;
        valtype = itypeGetTypeDcl(((RefNode*)recvtype)->vtexp);
    }
    switch (valtype->tag) {
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        // A read-only borrow held behind a borrow ('a' of 'Option[&T]'s Some(a)):
        // its clone is the same borrow, genericTypeIs. Reached only through the
        // outer borrow, since a borrow named directly clones to what it points at.
        if (recvtype->tag != RefTag || !refIsCopyBorrow(valtype))
            return 0;
        break;
    case IntNbrTag:
    case UintNbrTag:
    case FloatNbrTag:
    case VectorTag:
    case TTupleTag:
    case ArrayTag:
    case PtrTag:
    case VoidTag:
        break;
    case StructTag:
        if ((valtype->flags & TraitType) && !(valtype->flags & EnumType))
            return 0;
        if (iNsTypeFindFnField((INsTypeNode*)valtype, cloneName) != NULL)
            return 0;
        break;
    default:
        return 0;
    }
    if (itypeIsMove(valtype))
        return 0;
    if (recvtype->tag == RefTag)
        derefInject(&node->objfn);
    *nodep = (FnCallNode*)node->objfn;
    return 1;
}

// The type declaration an expression has, read from what is already known of it and without
// checking it: a variable's declared or inferred type, or a field of such a value. Answers
// NULL where that is not known (a call, a field not yet laid out), and the reference's target
// where the type is a reference.
static INode *fnCallPeekTypeDcl(INode *exp) {
    INode *vtype = NULL;
    if (isNameUseNode(exp)) {
        INode *dcl = nameUseGetDcl((NameUseNode*)exp);
        if (dcl && dcl->tag == VarDclTag)
            vtype = ((VarDclNode*)dcl)->vtype;
    }
    else if (exp->tag == FnCallTag) {
        FnCallNode *call = (FnCallNode*)exp;
        if (call->methfld && isNameUseNode(call->methfld) && call->args == NULL
            && !(call->flags & (FlagIndex | FlagOperator | FlagBorrow | FlagRange | FlagNew))) {
            INode *owner = fnCallPeekTypeDcl(call->objfn);
            if (owner && isMethodType(owner)) {
                INode *found = iNsTypeFindFnField((INsTypeNode*)owner, ((NameUseNode*)call->methfld)->namesym);
                if (found && found->tag == FieldDclTag)
                    vtype = ((FieldDclNode*)found)->vtype;
            }
        }
    }
    // 'w.get()[i].f': a call of one non-generic method of a type known here, by what it returns
    if (vtype == NULL && exp->tag == FnCallTag) {
        FnCallNode *call = (FnCallNode*)exp;
        // 'lists()[i].f': a call of one non-generic function
        if (call->methfld == NULL && call->args != NULL && isNameUseNode(call->objfn)
            && !(call->flags & (FlagIndex | FlagOperator | FlagBorrow | FlagRange | FlagNew))) {
            INode *fn = nameUseGetDcl((NameUseNode*)call->objfn);
            if (fn && fn->tag == FnDclTag && !(fn->flags & FlagMethFld) && ((FnDclNode*)fn)->genericinfo == NULL) {
                fnCallDemandCandidates(fn);
                INode *sig = ((FnDclNode*)fn)->vtype;
                if (sig && sig->tag == FnSigTag)
                    vtype = ((FnSigNode*)sig)->rettype;
            }
        }
        else if (call->methfld && isNameUseNode(call->methfld) && call->args != NULL
            && !(call->flags & (FlagIndex | FlagOperator | FlagBorrow | FlagRange | FlagNew))) {
            INode *owner = fnCallPeekTypeDcl(call->objfn);
            if (owner && isMethodType(owner)) {
                INode *found = iNsTypeFindFnField((INsTypeNode*)owner, ((NameUseNode*)call->methfld)->namesym);
                if (found && found->tag == FnDclTag && (found->flags & FlagMethFld)
                    && ((FnDclNode*)found)->genericinfo == NULL) {
                    fnCallDemandCandidates(found);
                    INode *sig = ((FnDclNode*)found)->vtype;
                    if (sig && sig->tag == FnSigTag)
                        vtype = ((FnSigNode*)sig)->rettype;
                }
            }
        }
    }
    if (vtype == NULL || !isTypeNode(vtype))
        return NULL;
    INode *dcl = itypeGetTypeDcl(vtype);
    if (dcl && dcl->tag == RefTag && isTypeNode(((RefNode*)dcl)->vtexp))
        dcl = itypeGetTypeDcl(((RefNode*)dcl)->vtexp);
    return dcl;
}

// The struct whose rows 'index', a plain 'x[i]', picks one of, where x's type declares SoaLayout
static StructNode *fnCallSoaOf(INode *index) {
    if (!fnCallIsPlainIndex(index))
        return NULL;
    FnCallNode *call = (FnCallNode*)index;
    if (call->objfn == NULL || call->args == NULL || call->args->used != 1)
        return NULL;
    INode *dcl = fnCallPeekTypeDcl(call->objfn);
    if (dcl == NULL || dcl->tag != StructTag || !structDeclaresTrait((StructNode*)dcl, soaLayoutTrait))
        return NULL;
    return (StructNode*)dcl;
}

// The row type of a SoaLayout struct instance, 'Pt' of 'SoaList[Pt]', as the name a message gives
static const char *fnCallSoaRowName(StructNode *soa) {
    Nodes *targs = itypeInstanceTypeArgs((INode*)soa);
    if (targs && targs->used > 0) {
        INode *arg = nodesGet(targs, 0);
        INode *dcl = isTypeNode(arg) ? itypeGetTypeDcl(arg) : NULL;
        Name *name = dcl ? inodeGetName(dcl) : NULL;
        if (name)
            return &name->namestr;
    }
    return "its row type";
}

// How a message names the list a row is of: 'ps' where it is a name, else 'the list'
static const char *fnCallSoaListName(INode *rcv) {
    if (isNameUseNode(rcv))
        return &((NameUseNode*)rcv)->namesym->namestr;
    if (rcv->tag == FnCallTag && ((FnCallNode*)rcv)->methfld && isNameUseNode(((FnCallNode*)rcv)->methfld))
        return &((NameUseNode*)((FnCallNode*)rcv)->methfld)->namesym->namestr;
    return "the list";
}

// 'ps[i].f' over a type declaring SoaLayout is the element of the column 'ps.f': 'ps.f[i]'. An
// ordinary field read and an ordinary index, so reads, '=', '+=', '++' and the borrows of the
// place follow the column's List rules with no permission logic of their own. The index node
// is reused as the new index, with the field read made its receiver, so the set-place mark an
// assignment or an operator laid on it (fnCallSetPlace) stays on the index that now is the
// place. The receiver 'ps' is unchecked until here: its type is read from what is known
// (fnCallPeekTypeDcl), and it is checked once, as the new field read's.
int fnCallSoaFieldLower(INode **placep) {
    if ((*placep)->tag != FnCallTag)
        return 0;
    FnCallNode *node = (FnCallNode*)*placep;
    if (node->methfld == NULL || !isNameUseNode(node->methfld) || node->args != NULL || node->objfn == NULL
        || (node->flags & (FlagIndex | FlagOperator | FlagBorrow | FlagRange | FlagNew)))
        return 0;
    StructNode *soa = fnCallSoaOf(node->objfn);
    if (soa == NULL)
        return 0;
    FnCallNode *index = (FnCallNode*)node->objfn;
    Name *name = ((NameUseNode*)node->methfld)->namesym;
    INode *found = iNsTypeFindFnField((INsTypeNode*)soa, name);
    if (found == NULL || found->tag != FieldDclTag) {
        errorMsgNode((INode*)node->methfld, ErrorSoaNoColumn,
            "'%s[i]' is a row of %s, which has no field '%s'. A row is read and written by the fields of %s.",
            fnCallSoaListName(index->objfn), fnCallSoaRowName(soa), &name->namestr, fnCallSoaRowName(soa));
        *placep = newErrorNode((INode*)node);
        return -1;
    }
    node->objfn = index->objfn;
    index->objfn = (INode*)node;
    inodeLexCopy((INode*)index, (INode*)node);
    *placep = (INode*)index;
    return 1;
}

static int fnCallSoaField(TypeCheckState *pstate, FnCallNode **nodep, INode *expectType) {
    int lowered = fnCallSoaFieldLower((INode**)nodep);
    if (lowered > 0)
        inodeTypeCheck(pstate, (INode**)nodep, expectType);
    return lowered != 0;
}

// 'ps[i]' over a type declaring SoaLayout, read as a whole row, is 'ps.rowAt(i)'. A row is not
// a place, so a write through the whole row ('ps[i] += r', '++') has none to go to: refused.
// Only a Copy row has a rowAt (a 'where T is Copy' of the method), which type checking the
// call says.
static int fnCallSoaRow(TypeCheckState *pstate, FnCallNode **nodep, INode *expectType) {
    FnCallNode *node = *nodep;
    StructNode *soa = fnCallSoaOf((INode*)node);
    if (soa == NULL)
        return 0;
    if (fnCallIsSetIndex(node)) {
        errorMsgNode((INode*)node, ErrorSoaRowBorrow,
            "A whole row of %s is written by '%s[i] = row' alone: it is split into columns, so it cannot be changed in place. Change one field, '%s[i].field = ...'.",
            fnCallSoaRowName(soa), fnCallSoaListName(node->objfn), fnCallSoaListName(node->objfn));
        *nodep = (FnCallNode*)newErrorNode((INode*)node);
        return 1;
    }
    FnCallNode *call = newFnCallLower((INode*)node, node->objfn, 0);
    call->methfld = (INode*)newMemberUseNode(nametblFind("rowAt", 5));
    inodeLexCopy(call->methfld, (INode*)node);
    call->args = node->args;
    *nodep = call;
    inodeTypeCheck(pstate, (INode**)nodep, expectType);
    return 1;
}

// 'ps[i] = r' over a type declaring SoaLayout is 'ps.setRowAt(i, r)'
int fnCallSoaRowAssign(TypeCheckState *pstate, AssignNode **nodep) {
    AssignNode *node = *nodep;
    if ((node->flags & FlagDestructAssign) || node->lval == NULL || node->lval->tag != FnCallTag)
        return 0;
    StructNode *soa = fnCallSoaOf(node->lval);
    if (soa == NULL)
        return 0;
    FnCallNode *index = (FnCallNode*)node->lval;
    FnCallNode *call = newFnCallLower((INode*)node, index->objfn, 0);
    call->methfld = (INode*)newMemberUseNode(nametblFind("setRowAt", 8));
    inodeLexCopy(call->methfld, (INode*)node);
    call->args = index->args;
    nodesAdd(&call->args, node->rval);
    *nodep = (AssignNode*)call;
    inodeTypeCheckAny(pstate, (INode**)nodep);
    return 1;
}

// A borrow of 'ps[i]', the whole row of a type declaring SoaLayout
int fnCallSoaRowBorrow(INode *place) {
    StructNode *soa = fnCallSoaOf(place);
    if (soa == NULL)
        return 0;
    INode *rcv = ((FnCallNode*)place)->objfn;
    errorMsgNode(place, ErrorSoaRowBorrow,
        "A row of %s cannot be borrowed whole: it is split into columns, so no one value holds it. Borrow a field of it, '&uni %s.field[i]' (or '&mut', '&'), or copy the row, 'let r = %s[i]'.",
        fnCallSoaRowName(soa), fnCallSoaListName(rcv), fnCallSoaListName(rcv));
    return 1;
}

// A path through an alias is a path through the type it names. Name resolution
// sees through an alias of a module, struct or trait, and a number's members ask
// for the type behind the name; a vector type is no declaration, so its routes
// ('load', 'gather') need the type itself in 'objfn'. A generic alias, 'Four[f32]',
// is expanded first: until then it is only a call
static void fnCallPathThroughAlias(TypeCheckState *pstate, FnCallNode *node) {
    if (node->methfld == NULL)
        return;
    if (node->objfn->tag == FnCallTag)
        genericAliasExpand(pstate, (FnCallNode**)&node->objfn);
    else if (isNameUseNode(node->objfn)) {
        INode *named = nameUseGetDcl((NameUseNode*)node->objfn);
        if (named && named->tag == VectorTag)
            node->objfn = named;
    }
}

static void fnCallTypeCheckNode(TypeCheckState *pstate, FnCallNode **nodep, INode *expectType) {
    FnCallNode *node = *nodep;

    // A '#each' among the arguments failed in the clone and said why; the arguments it would have
    // made are missing, which is not another error to report
    if (node->flags & FlagEachFailed) {
        *nodep = (FnCallNode*)newErrorNode((INode*)node);
        return;
    }

    // 'Items[i32]' over a generic alias: its target, with the arguments in
    if (genericAliasExpand(pstate, nodep))
        return;

    // 'C.Cursor' in an instance: the type C's argument says its bound's
    // associated type is, which stands in its place (genericAssocPathNameRes)
    if (genericAssocPathTypeCheck(pstate, (INode**)nodep))
        return;

    // '?a' over a parameter that a value was substituted for: not the Option type
    // name resolution could not yet tell it from, so the refusal it deferred
    if ((node->flags & FlagQuesProvisional) && node->methfld == NULL && node->args && node->args->used == 1
        && !isTypeNode(nodesGet(node->args, 0)) && !inodeIsProvisionalType(nodesGet(node->args, 0))) {
        errorMsgNode((INode*)node, ErrorInvType, "'?' is not valid here.");
        *nodep = (FnCallNode*)newErrorNode((INode*)node);
        return;
    }

    // 'T(1)': a call of a type that only a generic's substitution made one
    if (fnCallIsTypeCall(node))
        fnCallMarkConstruction(node);

    // 'Point(1, 2)': a construction, which selects one of the type's 'init's
    if (node->flags & FlagNew) {
        typeLitNewCheck(pstate, nodep, expectType);
        return;
    }

    // Set by the parser on the last suffix of a value term; name resolution has
    // read it (fnCallVariantTermNameRes), and it is gone from the node, not to be
    // taken for flow's FlagPartNoPrior, which shares its bit
    node->flags &= ~FlagValueTermCall;

    // 'Some(5)', 'Some[i32](5)': a variant called is constructed
    if (!(node->flags & (FlagIndex | FlagOperator)) && node->methfld == NULL && node->args != NULL
        && fnCallVariantCall(pstate, node))
        return;

    // The step of a numeric range 'each', which the parser built before its counter's
    // type was known: a float counter is assigned, any other stepped by the operator
    if (node->methfld && isNameUseNode(node->methfld) && node->args
        && ((NameUseNode*)node->methfld)->namesym == eachRangeStepName
        && eachRangeStepLower(pstate, nodep))
        return;

    // A callee a global's 'use' clause folded into this module is reached through
    // that global, so the call is rewritten to 'global.name(...)' before anything
    // below reads the callee. Ahead of every other test here deliberately: from
    // this point the node is an ordinary member call, so the macro-method probe,
    // overload selection, the receiver adjustments and generation all see the
    // path the author could have written, and none of them learns about folding.
    if (isNameUseNode(node->objfn) && node->methfld == NULL) {
        AliasDclNode *alias = (AliasDclNode*)((NameUseNode*)node->objfn)->dclnode;
        if (alias && alias->tag == AliasDclTag && alias->through) {
            FnCallNode *access = aliasDclThroughAccess(alias, node->objfn);
            node->objfn = access->objfn;
            node->methfld = access->methfld;
        }
    }

    // 'ps[i].f' and 'ps[i]' over a type declaring SoaLayout: the column's element, and the
    // whole row's 'rowAt'. Ahead of the operator macros and the index lowering below, which
    // would look for a '[]' that such a type does not have.
    if (fnCallSoaField(pstate, nodep, expectType) || fnCallSoaRow(pstate, nodep, expectType))
        return;

    // 'x[i] += 1', 'x[i].f++': an operator changing its operand in place
    // writes to it, so every index in its place is in set position, as an
    // assignment's are (assignTypeCheck). The marks stay: the node is checked
    // once, and none is another's.
    if ((node->flags & FlagLvalOp) && node->objfn)
        fnCallSetPlace(node->objfn);

    // 'stack[i64].make[f64]', 'stack[i64].twice[3]': a member named through an
    // instance of a generic module, given type arguments or a macro's. The path
    // is collapsed first, once the instance is made, and the member is left
    // unchecked (fnCallInstanceMember), so the brackets follow the instance's
    // member named directly, as they follow 'm.make' in 'm.make[f64]'.
    if ((node->flags & FlagIndex) && node->methfld == NULL && fnCallGenModMember(node->objfn)) {
        FnCallNode *path = (FnCallNode*)node->objfn;
        inodeTypeCheckAny(pstate, &path->objfn);
        NameUseNode *member = inodeIsError(path->objfn) || !nameUseNames(path->objfn, ModuleTag)
            ? NULL : fnCallInstanceMember(pstate, path);
        if (member == NULL) {
            node->vtype = errorType;
            return;
        }
        node->objfn = (INode*)member;
    }

    // 'h.pick[i32](6)': a generic method given its type arguments
    if (fnCallMethodTypeArgs(pstate, nodep))
        return;

    // If we have a true macro, go handle it elsewhere
    // Note: Macros don't want us to type check arguments until after substitution
    //
    // Only when the macro name is what is being called. An operator or method
    // application builds the same node shape as a call -- 'TWO + 1' is
    // objfn 'TWO', methfld '+', one argument -- so methfld is what tells the two
    // apart. With it set, the name is the receiver a value is expected of, and
    // it expands below like the name in any other value position; the operator
    // is then applied to what it expanded to.
    if (nameUseNames(node->objfn, MacroDclTag) && node->methfld == NULL) {
        macroCallTypeCheck(pstate, nodep);
        return;
    }
    // 'm[i32](x)': a macro given its type arguments in brackets, then its
    // value arguments in parentheses
    if (node->methfld == NULL && !(node->flags & (FlagIndex | FlagOperator)) && node->objfn->tag == FnCallTag
        && (node->objfn->flags & FlagIndex) && !(node->objfn->flags & FlagRange)
        && ((FnCallNode*)node->objfn)->methfld == NULL
        && nameUseNames(((FnCallNode*)node->objfn)->objfn, MacroDclTag)) {
        macroCallTypeArgsTypeCheck(pstate, nodep);
        return;
    }

    // '<-' given a list of entries, entries other than plain values, or the
    // contents of a construction becomes the applications they stand for
    // (contents.c). Ahead of the arguments below, because the list is taken
    // apart rather than checked as an argument in its own right.
    if (textSendLower(pstate, nodep))
        return;
    if (contentsIsAppend(node)) {
        contentsLower(pstate, nodep);
        return;
    }

    // 'Rc[mut, Node]' is a managed reference type, lowered here before the
    // struct-literal pass below could take its head for a literal's struct.
    // Told from the region's value in brackets, 'Rc[1usize]' -- a struct's
    // literal, refused below -- by its arguments being types
    // (itypeIsManagedRefType).
    if (itypeIsManagedRefType((INode*)node)) {
        fnCallLowerManagedRef(pstate, nodep);
        return;
    }
    if (fnCallRefusePermArg(nodep))
        return;

    // Seen through here, once, ahead of every route a member of a type takes
    fnCallPathThroughAlias(pstate, node);

    // 'Vector[f32, 4].load(s, at)': the vector type's function, named directly
    // from here on, so it is called as any function is
    if (vectorStaticCall(pstate, node))
        return;

    // An overload name has no value of its own, so it is only legal here, naming what
    // is called. Skipping the ordinary name-use check leaves that check free to reject
    // the overload name everywhere else.
    int calleeIsOverload = nameUseNames(node->objfn, FnOverloadDclTag);
    // Not checked as a name, so a generic base's overload name, bare inside an
    // extension's braces, is pointed at its instance's set here
    if (calleeIsOverload)
        nameUseBaseInstanceMember(pstate, (NameUseNode*)node->objfn);

    // A member named on a receiver may be a macro method, and a macro's
    // arguments stay unchecked until they have been substituted -- so the
    // receiver alone is checked first, its type asked what the name binds, and
    // only then are the arguments checked. An operator is never a macro, and
    // keeps the order the arguments always had. A member slot holding a tuple
    // index rather than a name is not a member access by name.
    int objfnChecked = 0;
    // The signature whose parameter types the arguments are checked against,
    // when one declaration is all the callee can be, and the parameter the
    // first written argument fills
    FnSigNode *argsig = NULL;
    uint32_t firstparm = 0;
    // Where the callee is a generic, or an overload set, a closure literal
    // among the arguments takes its signature from the parameter it fills once
    // the other arguments are checked (closure.c)
    FnDclNode *gengeneric = NULL;
    INode *overloadset = NULL;
    // 'List.from(it)': a generic type's static function, its type inferred once
    // the arguments are checked
    Nodes *ownerstatics = fnCallGenericStatics(node);
    if (calleeIsOverload && node->methfld == NULL && !(node->flags & FlagIndex) && !ownerstatics)
        overloadset = nameUseGetDcl((NameUseNode*)node->objfn);
    // An operator whose method is a macro expands it, its operands unchecked
    // (fnCallOperatorMacro). One that is not goes on with its receiver checked.
    int opchecked = 0;
    if (!calleeIsOverload && fnCallOperatorMacro(pstate, nodep, &opchecked))
        return;
    if (opchecked) {
        objfnChecked = 1;
        if (inodeIsError(node->objfn)) {
            node->vtype = errorType;
            return;
        }
    }
    if (node->methfld && isNameUseNode(node->methfld)
        && !(node->flags & FlagOperator) && !calleeIsOverload) {
        if (node->flags & FlagRcvChecked)
            node->flags &= ~FlagRcvChecked;
        else
            inodeTypeCheckAny(pstate, &node->objfn);
        objfnChecked = 1;
        if (inodeIsError(node->objfn)) {
            // The receiver was reported where it was declared, so this body shows no
            // error of its own and its arguments stay unchecked: flow must not walk
            // them (fnDclTypeCheck)
            if (errors)
                ++errorsPassedOver;
            node->vtype = errorType;
            return;
        }
        // A name narrowed to a variant, naming a member only that variant has (narrow.h)
        narrowReceiver(pstate, node);
        fnCallReadThroughRefs(node);
        if (node->vtype == errorType)
            return;
        // 'stack[i64].push(x)': a path through an instance of a generic module,
        // which exists only now that the instantiation above made it
        if (nameUseNames(node->objfn, ModuleTag)) {
            if (fnCallModuleInstancePath(pstate, nodep))
                return;
            objfnChecked = 0;
            calleeIsOverload = nameUseNames(node->objfn, FnOverloadDclTag);
        }
        // 'List[i64].empty()': a path through an instance of a generic type,
        // which likewise exists only now
        else if (isTypeNode(node->objfn) && nameUseNames(node->objfn, StructTag)) {
            if (fnCallTypeInstancePath(pstate, nodep))
                return;
            if (node->methfld == NULL) {
                objfnChecked = 0;
                calleeIsOverload = nameUseNames(node->objfn, FnOverloadDclTag);
            }
        }
        // 'Vector[f32, 4].from(a)': a vector's conversion, from an array or a vector
        else if (vectorFromCall(pstate, nodep))
            return;
        // 'u64.from(count)': a number type's conversion
        else if (fnCallNumberFrom(pstate, nodep))
            return;
        // 'i32.parse(text)', 'u8.tryFrom(x)': made through core's generic functions
        else if (fnCallNumberConvert(pstate, nodep))
            return;
        // 'f64.pi': a constant of a number type
        else if (fnCallNumberConst(pstate, nodep))
            return;
        // 'f32.fromBits(b)': a static function of a number type
        else if (fnCallNumberStatic(node)) {
            objfnChecked = 0;
            calleeIsOverload = nameUseNames(node->objfn, FnOverloadDclTag);
        }
        else if (isExpNode(node->objfn)) {
            INode *rcvtype = iexpGetDerefTypeDcl(node->objfn);
            if (isMethodType(rcvtype)) {
                Name *membersym = ((NameUseNode*)node->methfld)->namesym;
                INode *found = iNsTypeFindFnField((INsTypeNode*)rcvtype, membersym);
                int folded = found && found->tag == AliasDclTag;
                if (folded)
                    found = aliasDclResolve(found);
                // 't.profile(3.)' with a field of that name calls what the field
                // holds, as '(t.profile)(3.)' does. A field and a method never share
                // a name, so it cannot be a method's call.
                if (found && found->tag == FieldDclTag && node->args != NULL && (found->flags & FlagMethFld)
                    && !(node->flags & (FlagIndex | FlagOperator))) {
                    if (!fnCallFieldCall(pstate, node, (FieldDclNode*)found, rcvtype)) {
                        *((INode**)nodep) = newErrorNode((INode*)node);
                        return;
                    }
                    objfnChecked = 0;
                    found = NULL;
                }
                if (found && found->tag == MacroDclTag && (found->flags & FlagMethFld)) {
                    // A folded macro method expands with the field it was
                    // folded through as its self, as a folded method runs with it
                    if (folded)
                        structFoldReceiver(pstate, (StructNode*)rcvtype, membersym, &node->objfn, (INode*)node);
                    macroMethodTypeCheck(pstate, nodep, (MacroDclNode*)found, NULL);
                    return;
                }
                // One method, not generic: its parameters after 'self' are
                // what the arguments are wanted as
                if (found && found->tag == FnDclTag && (found->flags & FlagMethFld)
                    && ((FnDclNode*)found)->genericinfo == NULL) {
                    fnCallDemandCandidates(found);
                    argsig = (FnSigNode*)((FnDclNode*)found)->vtype;
                    firstparm = 1;
                }
                else if (found && found->tag == FnDclTag && (found->flags & FlagMethFld)) {
                    gengeneric = (FnDclNode*)found;
                    firstparm = 1;
                }
                else if (found && found->tag == FnOverloadDclTag && (found->flags & FlagMethFld)) {
                    overloadset = found;
                    firstparm = 1;
                }
            }
        }
    }
    // A function named directly, one declaration and not generic, is checked
    // ahead of its arguments, so its parameters are what they are wanted as. A
    // method's name written bare is 'self.method', whose 'self' is not written.
    // One such function is checked for as the generic it is with the type's
    // parameters before its own, so closures and branches get their types
    else if (ownerstatics) {
        if (ownerstatics->used == 1)
            gengeneric = genericOwnerProxy((FnDclNode*)nodesGet(ownerstatics, 0));
    }
    else if (node->methfld == NULL && !(node->flags & FlagIndex) && !calleeIsOverload
        && nameUseNames(node->objfn, FnDclTag)) {
        INode *dcl = nameUseGetDcl((NameUseNode*)node->objfn);
        if (genericGetInfo(dcl) == NULL) {
            inodeTypeCheckAny(pstate, &node->objfn);
            objfnChecked = 1;
            INode *sig = inodeIsError(node->objfn) ? NULL : iexpGetDerefTypeDcl(node->objfn);
            if (sig && sig->tag == FnSigTag) {
                argsig = (FnSigNode*)sig;
                firstparm = (dcl->flags & FlagMethFld) && !(node->objfn->flags & FlagQualified) ? 1 : 0;
            }
        }
        else if (dcl->tag == FnDclTag) {
            // A generic function of a generic type, reached through the type itself
            // ('Bag.from(x)' on 'struct Bag[T]'): the same refusal a plain method
            // gets in nameUseTypeCheck. Without it the function's instance is made
            // with the type's own parameter unbound, which the clone dereferenced
            if (nameUseTemplateMember((NameUseNode*)node->objfn, dcl)) {
                node->vtype = errorType;
                return;
            }
            gengeneric = (FnDclNode*)dcl;
            firstparm = (dcl->flags & FlagMethFld) && !(node->objfn->flags & FlagQualified) ? 1 : 0;
        }
    }
    // A struct's literal, the struct named directly and not generic: its
    // fields are what its values are wanted as
    StructNode *litstruct = NULL;
    if (node->methfld == NULL && (node->flags & FlagIndex) && isTypeNode(node->objfn)
        && nameUseNames(node->objfn, StructTag)
        && genericGetInfo(nameUseGetDcl((NameUseNode*)node->objfn)) == NULL) {
        inodeTypeCheckAny(pstate, &node->objfn);
        objfnChecked = 1;
        INode *littype = itypeGetTypeDcl(node->objfn);
        if (littype->tag == StructTag)
            litstruct = (StructNode*)littype;
    }
    // A generic variant constructed, 'Some(None)': its values are wanted as the
    // type its fields have once the other values and where it goes say what
    // its type parameters are, so a construction among them waits for those
    StructNode *genlit = NULL;
    if (node->methfld == NULL && (node->flags & FlagIndex) && (node->flags & FlagCtorParen) && node->args
        && fnCallVariantNamed(node->objfn) && fnCallVariantNamed(node->objfn)->genericinfo)
        genlit = fnCallVariantNamed(node->objfn);

    // An operator whose one argument is a call, 'x == None' or 'xs <- make()',
    // is checked receiver first, as a method call is, so the argument can be
    // wanted as what the receiver says: its own type for '==' and '!=', the
    // type the receiver's '<-' takes for an append. Any other operand keeps
    // the order it always had, the argument first, since a macro method's
    // argument is not checked until the macro has expanded.
    //
    // An 'if' or 'match' as the argument of an arithmetic or comparison operator
    // is wanted as the receiver's number type too: its branches that are literals
    // are that type, as a literal there is ('x * (if c {1.25} else {0.8})').
    INode *opexpect = NULL;
    Name *argopname = fnCallOperatorName(node);
    int branching = argopname && node->args && node->args->used == 1 && fnCallArgBranches(nodesGet(node->args, 0));
    int numericif = branching && fnCallIsNumericOp(argopname);
    if (argopname && node->args && node->args->used == 1
        && (branching || ((argopname == eqName || argopname == neName || argopname == lessDashName)
            && fnCallArgMayInfer(nodesGet(node->args, 0))))
        && (!objfnChecked || opchecked) && !calleeIsOverload
        && (!isNameUseNode(node->objfn) || nameUseNames(node->objfn, VarDclTag) || nameUseNames(node->objfn, ConstDclTag))) {
        if (!objfnChecked) {
            inodeTypeCheckAny(pstate, &node->objfn);
            objfnChecked = 1;
            if (inodeIsError(node->objfn)) {
                node->vtype = errorType;
                return;
            }
        }
        if (isExpNode(node->objfn)) {
            INode *rcvtype = iexpGetDerefTypeDcl(node->objfn);
            if (argopname == lessDashName) {
                INode *found = isMethodType(rcvtype) ? iNsTypeFindFnField((INsTypeNode*)rcvtype, argopname) : NULL;
                if (found)
                    opexpect = fnCallArgAgreed(found, 1, 0, 1);
            }
            else if (numericif && fnCallOperandNumber(node->objfn)) {
                // (a receiver that is an untyped literal is no type to want: it takes the argument's;
                // nor is a pointer or a reference to a number)
                opexpect = fnCallOperandNumber(node->objfn);
            }
            else if (argopname == eqName || argopname == neName) {
                if (!(branching && litIsUntypedNumber(node->objfn)))
                    opexpect = rcvtype;
            }
            else if (branching && !litIsUntypedNumber(node->objfn) && iexpGetTypeDcl(node->objfn)->tag != PtrTag) {
                // (nor does a pointer receiver push: 'rcvtype' reads through a pointer to its
                // target, whose '+' is not the pointer's own, so 'p + (if c {2usize} else {0usize})' keeps the order it had)
                // (a receiver that is an untyped literal has not taken its type yet, so its default
                // type is no type to want: it takes the argument's, '0.18 * (if c {1.} else {x})')
                // The type the receiver's method takes there, when every candidate agrees on one
                INode *found = isMethodType(rcvtype) ? iNsTypeFindFnField((INsTypeNode*)rcvtype, argopname) : NULL;
                if (found)
                    opexpect = fnCallArgAgreed(found, 1, 0, 1);
            }
        }
    }

    // Type check arguments (methfld is handled later), each against the type of
    // the parameter or field it fills when the callee is already known. That is
    // what lets an 'if', a block or an array literal passed as an argument be
    // coerced branch by branch, as it is when a variable of that type is
    // initialized with it. Overload selection needs the arguments' own types
    // to choose, so an overload set's arguments are checked with no expectation,
    // but for a call among them, which is wanted as the type every candidate
    // declares there when they all agree on one.
    INode **argsp;
    uint32_t cnt;
    // A generic type's written type arguments are named, not held: whatever
    // holds one by value lays it out itself (structTypeSettle), so while a
    // layout is in flight an argument that is itself an instance is checked as
    // a reference's target is (refTargetTypeCheck). 'List[Option[Node]]' in a
    // field of Node makes the 'Option[Node]' without laying it out, as
    // 'List[Node]' makes 'Node'.
    int argsnamed = structValueInFlight() && node->methfld == NULL && node->args
        && (node->flags & FlagIndex) && !(node->flags & (FlagCtorParen | FlagNew))
        && isTypeNode(node->objfn) && nameUseNames(node->objfn, StructTag)
        && genericGetInfo(nameUseGetDcl((NameUseNode*)node->objfn)) != NULL;
    // The same for an argument written as a plain type's name, but when the
    // generic's instances hold values by value: a struct or an enum, not a trait
    // (whose argument is checked when the trait is used)
    int namesnamed = argsnamed && (!(nameUseGetDcl((NameUseNode*)node->objfn)->flags & TraitType)
        || (nameUseGetDcl((NameUseNode*)node->objfn)->flags & (HasTagField | SameSize)));
    if (node->args) {
        uint32_t argi = 0;
        // The variants of non-generic enums among the arguments, found before they are
        // checked (a check replaces the call): a sibling's type parameter is not read
        // off one, as the place may say it is their enum
        uint32_t variants = 0;
        if (gengeneric || genlit)
            for (nodesFor(node->args, cnt, argsp)) {
                if (argi < 32 && fnCallArgIsPlainVariant(*argsp))
                    variants |= 1u << argi;
                ++argi;
            }
        argi = 0;
        uint32_t ovfirst = firstparm;
        if (overloadset && overloadset->tag == FnOverloadDclTag && node->methfld == NULL
            && (nodesGet(((FnOverloadDclNode*)overloadset)->overloads, 0)->flags & FlagMethFld)
            && !(node->objfn->flags & FlagQualified))
            ovfirst = 1;
        for (nodesFor(node->args, cnt, argsp)) {
            INode *expect = unknownType;
            if (argsig && firstparm + argi < argsig->parms->used)
                expect = ((IExpNode*)nodesGet(argsig->parms, firstparm + argi))->vtype;
            else if (litstruct) {
                FieldDclNode *field = fnCallTypeLitField(litstruct, node->args, argi);
                if (field)
                    expect = field->vtype;
            }
            else if (opexpect)
                expect = opexpect;
            else if (overloadset && fnCallArgMayInfer(*argsp)) {
                INode *agreed = fnCallArgAgreed(overloadset, ovfirst, argi, node->args->used);
                if (agreed)
                    expect = agreed;
            }
            // A closure literal given to a generic or an overload set waits for
            // the other arguments, which say what its signature is
            if ((*argsp)->tag == ClosureTag && (gengeneric || overloadset)) {
                ++argi;
                continue;
            }
            // So does a construction only its place can type ('None'), given to a
            // generic function or variant: the other arguments, and where the call's
            // value goes, may say what its type parameters are
            // An 'if', 'match' or block given to a generic waits the same way: once the other
            // arguments and the call's place have said what its type parameters are, its
            // branches are wanted as the parameter's type
            if ((gengeneric || genlit) && (fnCallArgIsCtor(*argsp) || (gengeneric && fnCallArgBranches(*argsp)))) {
                ++argi;
                continue;
            }
            if ((*argsp)->tag == ClosureTag)
                fnCallCheckClosureArg(pstate, argsp, expect);
            else if (argsnamed && ((*argsp)->tag == FnCallTag || (namesnamed && nameUseNames(*argsp, StructTag)))) {
                structTargetEnter();
                inodeTypeCheck(pstate, argsp, expect);
                structTargetExit();
            }
            else
                inodeTypeCheck(pstate, argsp, expect);
            ++argi;
        }
        if (gengeneric || genlit) {
            argi = 0;
            for (nodesFor(node->args, cnt, argsp)) {
                int ctor = fnCallArgIsCtor(*argsp);
                int plain = argi < 32 && (variants & (1u << argi)) != 0;
                if (ctor || plain || (gengeneric && fnCallArgBranches(*argsp))) {
                    INode *wanted = gengeneric
                        ? genericFnArgExpect(pstate, gengeneric, node->args, argi, firstparm, expectType, variants)
                        : genericStructArgExpect(pstate, genlit, node->args, argi, expectType, variants);
                    if (!plain)
                        inodeTypeCheck(pstate, argsp, wanted ? wanted : unknownType);
                    // Its type is the enum its parameter takes, not the variant it
                    // is: the call reads its type parameters off the arguments
                    if ((ctor || plain) && wanted && isExpNode(*argsp) && !inodeIsError(*argsp))
                        iexpCoerceIn(pstate, argsp, wanted);
                }
                ++argi;
            }
        }
        if (gengeneric || overloadset) {
            if (!fnCallClosureArgs(pstate, node, gengeneric, overloadset, firstparm)) {
                node->vtype = errorType;
                return;
            }
        }
    }

    if (ownerstatics) {
        if (!fnCallInferOwner(pstate, nodep, ownerstatics, expectType))
            return;
        calleeIsOverload = nameUseNames(node->objfn, FnOverloadDclTag);
        objfnChecked = 0;
    }

    // Perform generic substitution (if requested) and quit if that finishes processing
    if (genericSubstitute(pstate, nodep, expectType))
        return;

    // 'None == x': a construction only its place can type, as the receiver of a
    // comparison, is typed as the other side is, which is checked by now
    INode *rcvexpect = NULL;
    if (!calleeIsOverload && !objfnChecked && argopname && (argopname == eqName || argopname == neName)
        && node->args && node->args->used == 1 && fnCallArgNeedsExpected(node->objfn)) {
        INode *other = nodesGet(node->args, 0);
        if (isExpNode(other) && !inodeIsError(other) && ((IExpNode*)other)->vtype != unknownType
            && ((IExpNode*)other)->vtype != NULL)
            rcvexpect = iexpGetDerefTypeDcl(other);
    }
    // An 'if' as the receiver of a number operator, '(if c {1.} else {2.}) * x': its
    // branches that are literals are the other operand's number type, as it is for the
    // 'if' on the right (numericif above)
    if (!rcvexpect && !calleeIsOverload && !objfnChecked && argopname && fnCallIsNumericOp(argopname)
        && node->args && node->args->used == 1 && node->objfn->tag == IfTag)
        rcvexpect = fnCallOperandNumber(nodesGet(node->args, 0));
    if (rcvexpect) {
        inodeTypeCheck(pstate, &node->objfn, rcvexpect);
        objfnChecked = 1;
    }
    else if (!calleeIsOverload && !objfnChecked)
        inodeTypeCheckAny(pstate, &node->objfn);

    // A callee already reported as bad -- a generic that could not be
    // instantiated, say -- leaves nothing to call. The call inherits the mark
    // rather than earning a second diagnostic saying its callee is not callable.
    if (inodeIsError(node->objfn)) {
        node->vtype = errorType;
        return;
    }
    narrowReceiver(pstate, node);
    fnCallReadThroughRefs(node);
    if (node->vtype == errorType)
        return;

    // All arguments must now be expressions
    int badarg = 0;
    if (node->args) {
        for (nodesFor(node->args, cnt, argsp))
            if (!isExpNode(*argsp)) {
                errorMsgNode(*argsp, ErrorNotTyped, "Expected a typed expression.");
                badarg = 1;
            }
    }
    if (badarg) {
        node->vtype = errorType;
        return;
    }

    // 'name: value' is a type literal's alone; a function, method, closure or
    // initializer call and an index have no parameter a name is matched to
    int isTypeLit = isTypeNode(node->objfn) && (node->flags & FlagIndex);
    if (!isTypeLit && namedValRefuseArgs(node->args, node->flags & FlagIndex ? "an index" : "a call")) {
        node->vtype = errorType;
        return;
    }

    // An expression made only of untyped number literals is one such literal, as
    // its place may type it (litFoldUntyped)
    if ((node->flags & FlagOperator) && litFoldUntyped(node)) {
        INode *folded = (INode*)node;
        if (expectType != NULL && expectType != unknownType && expectType != noCareType)
            litAdoptNumberType(&folded, expectType);
        *(INode**)nodep = folded;
        return;
    }

    // If objfn is a type: a literal in brackets, or the type called
    if (isTypeNode(node->objfn)) {
        // A literal in brackets: a variant's (built from 'Some(x)' or the bare name, marked
        // FlagCtorParen, else refused) or a struct's, refused
        // but where an allocation takes it as its value (typeLitTypeCheck)
        if (node->flags & FlagIndex) {
            node->tag = TypeLitTag;
            node->vtype = node->objfn;
            typeLitTypeCheck(pstate, *nodep);
            return;
        }
        // A member named on a type is a path through that type's namespace, and
        // name resolution collapses every path whose base it can see: a module,
        // a struct or a trait. One that arrives here is one it could not -- an
        // alias, a number type's member other than 'from' (fnCallNumberFrom
        // took that), a generic parameter, or a generic instance's member other
        // than a function, const or alias (fnCallTypeInstancePath took those). Diagnosed rather
        // than left to read as a bad call.
        if (node->methfld != NULL) {
            // A name a struct (a generic's instance, 'T.maxValue' at a struct) does
            // not declare: it is the struct that lacks it
            INode *owner = itypeGetTypeDcl(node->objfn);
            if (isNameUseNode(node->methfld) && owner && owner->tag == StructTag
                && namespaceFind(&((StructNode*)owner)->namespace, ((NameUseNode*)node->methfld)->namesym) == NULL
                && actorOfHandle(owner) == NULL) {
                errorMsgNode(node->methfld, ErrorUnkName, "%s has no constant or member named %s.",
                    &inodeGetName(owner)->namestr, &((NameUseNode*)node->methfld)->namesym->namestr);
                node->vtype = errorType;
                return;
            }
            if (isNameUseNode(node->methfld) && owner && owner->tag == VectorTag
                && iNsTypeFindFnField((INsTypeNode*)owner, ((NameUseNode*)node->methfld)->namesym) == NULL) {
                errorMsgNode(node->methfld, ErrorUnkName, "%s has no member named %s.",
                    itypeName(owner), &((NameUseNode*)node->methfld)->namesym->namestr);
                node->vtype = errorType;
                return;
            }
            errorMsgNode(node->objfn, ErrorUnkName,
                "A path may pass through a module, a struct or a trait, and a number type has 'from'; reaching a member through anything else is not built.");
            node->vtype = errorType;
            return;
        }
        // A type called is a construction, which runs one of its 'init's
        // (typeLitNewCheck). Name resolution marks the calls whose callee was
        // a type then; this one is a type only now that its callee is checked
        fnCallMarkConstruction(node);
        typeLitNewArgsChecked(pstate, nodep);
        return;
    }
    
    if (!isExpNode(node->objfn)) {
        errorMsgNode(node->objfn, ErrorNotTyped, "Expected a typed expression.");
        node->vtype = errorType;
        return;
    }

    // If objfn is the name of a method/field, rewrite to: self.method
    if (isNameUseNode(node->objfn) && isExpNode(node->objfn)
        && ((NameUseNode*)node->objfn)->dclnode->flags & FlagMethFld
        && !(node->objfn->flags & FlagQualified)) {
        // Only a method has a receiver to reach a method through: not a static
        // function's body, and not a signature, which is checked with no
        // function of its own around it -- as for a bare field name, in
        // nameUseTypeCheck. A member's name hides a module of the same name
        // inside its type, so 'mesh.Mesh' in the signature of a method named
        // 'mesh' arrives here.
        // (A closure's '()' reaches it through the self of the method the
        // closure is written in.)
        if (pstate->fn == NULL || !(pstate->fn->flags & FlagMethFld)
            || (pstate->fn->closure && pstate->fn->closure->outerself == NULL)) {
            nameUseNoSelf(pstate, (NameUseNode*)node->objfn);
            node->vtype = errorType;
            return;
        }
        // Build a resolved 'self' node
        NameUseNode *selfnode = newNameUseNode(selfName);
        selfnode->dclnode = closureSelfParm(pstate->fn);
        selfnode->vtype = ((VarDclNode*)selfnode->dclnode)->vtype;
        // Reuse existing fncallnode if we can
        if (node->methfld == NULL) {
            node->methfld = node->objfn;
            node->objfn = (INode*)selfnode;
            // The self a closure reaches a member through is a variable it borrows
            if (pstate->fn->closure)
                inodeTypeCheckAny(pstate, &node->objfn);
        }
        else {
            // Re-purpose objfn as self.method
            FnCallNode *fncall = newFnCallNode((INode *)selfnode, 0);
            fncall->methfld = node->objfn;
            copyNodeLex(fncall, node->objfn); // Copy lexer info into injected node in case it has errors
            node->objfn = (INode*)fncall;
            inodeTypeCheckAny(pstate, &node->objfn);
        }
    }

    // A call whose callee names an overload set selects its one viable candidate
    if (nameUseNames(node->objfn, FnOverloadDclTag)) {
        if (fnCallLowerOverloadFn(pstate, nodep))
            return;
        // The candidate was a generic, and its instance is now the callee
        inodeTypeCheckAny(pstate, &node->objfn);
        if (inodeIsError(node->objfn)) {
            node->vtype = errorType;
            return;
        }
        if (!isExpNode(node->objfn)) {
            errorMsgNode(node->objfn, ErrorNotTyped, "Expected a typed expression.");
            node->vtype = errorType;
            return;
        }
    }

    // A 'null' compared with a pointer, on either side, is that pointer's type
    if (!fnCallTypeNullOperands(node))
        return;

    // Text of different kinds compared: a lending operand is its borrow
    fnCallLentOperands(pstate, node);

    // A receiver that is an index place, 'x[i].m()', 'x[i].f', 'x[i] + 1' or
    // 'x[i][j]', is reached through the borrow '[]' lent, as any receiver
    // held by reference is: the method, field or operator selected and the
    // relowering of a receiver that must write (fnCallIndexAsMut) see the call
    if (derefIsIndexPlace(node->objfn))
        node->objfn = ((StarNode*)node->objfn)->vtexp;

    // 'v.x': a vector's lane named x, y, z or w is the index 'v[0]' ... 'v[3]'
    if (vectorLaneName(node) && node->vtype == errorType)
        return;

    // 'x.clone()' of a Copy type with no 'clone' is the value
    if (fnCallCloneCopy(nodep))
        return;

    // 'x.toDebug(out)' of a type that declares none: generated when asked (debugfn.c)
    if (fnCallDebugLower(pstate, nodep, 0))
        return;

    // Handle when method operator requires an lval
    // This is true for ++, --, <- and operator-equals (+=)
    INode *objtype = iexpGetTypeDcl(node->objfn);
    if (node->flags & FlagLvalOp) {
        // Lower opassign for method-based types with extra logic. A reference
        // to such a type takes the same path, so a type that declares no '+='
        // reaches the rewrite to '+' through a reference as it does by value.
        if ((node->flags & FlagOpAssgn) && fnCallOpAssgnMethodType(objtype)) {
            fnCallOpAssgn(pstate, nodep);
            return;
        }

        // Turn objfn into &mut objfn, unless it already is a reference
        if (!fnCallIsRefReceiver(objtype)) {
            borrowMutRef(&node->objfn, objtype, newPermUseNode(mutPerm));
            objtype = iexpGetTypeDcl(node->objfn);
        }
    }

    // '===' and '!==' ask whether two references are the same place, which a value
    // that is neither a reference nor a pointer does not have. Refused here, ahead
    // of the dispatch, because a type's own namespace is not asked: identity is not
    // an operator a type declares.
    Name *opname = fnCallOperatorName(node);
    if ((opname == sameName || opname == notSameName) && !fnCallHasPlace(objtype)) {
        errorMsgNode((INode*)node, ErrorSameNotRef,
            "`%s` asks whether two references point to the same place, and this is not a reference or a pointer. Use `%s` to compare values.",
            &opname->namestr, opname == sameName ? "==" : "!=");
        node->vtype = errorType;
        return;
    }

    // A derived '!=': this node becomes the '==' application, lowered below like
    // any other, and a '!' takes its place in the tree
    LogicNode *derivedne = NULL;
    if (fnCallNeFromEq(node, objtype)) {
        ((NameUseNode*)node->methfld)->namesym = eqName;
        opname = eqName;
        derivedne = newLogicNode(NotLogicTag);
        inodeLexCopy((INode*)derivedne, (INode*)node);
        derivedne->lexp = (INode*)node;
        *((INode**)nodep) = (INode*)derivedne;
    }

    // An empty variant on the left of '==' against a value of its enum, 'None[i64][] == x',
    // asks the same question as the other way round
    if ((opname == eqName || opname == neName) && objtype->tag == StructTag
        && !(objtype->flags & (EnumType | TraitType)) && (objtype->flags & HasTagField)
        && structBaseTraitDcl((StructNode*)objtype) != NULL
        && fnCallLowerEnumTagTest(pstate, node, structBaseTraitDcl((StructNode*)objtype))) {
        // (a variant declares no '==' to derive the '!=' from)
        if (opname == neName) {
            derivedne = newLogicNode(NotLogicTag);
            inodeLexCopy((INode*)derivedne, (INode*)node);
            derivedne->lexp = (INode*)node;
            *((INode**)nodep) = (INode*)derivedne;
        }
        goto tagtested;
    }

    // An enum against an empty variant of it, 'x == None', asks the tag alone, whether
    // the enum's '==' is the compiler's or one written (Option's and Result's are
    // written, where their payload is Eq, against another of the enum)
    if (opname == eqName && objtype->tag == StructTag && (objtype->flags & EnumType)
        && fnCallLowerEnumTagTest(pstate, node, (StructNode*)objtype))
        goto tagtested;

    // An owner of 'Array[T]' indexed is indexed as the slice it lends
    int lent = fnCallBodyAsSlice(pstate, node);
    if (lent < 0) {
        node->vtype = errorType;
        return;
    }
    if (lent)
        objtype = iexpGetTypeDcl(node->objfn);

    // A range borrowed from text, '&s[a..<b]', is a call of the text's 'slice'
    if ((node->flags & FlagRange) && fnCallLowerStrRange(pstate, node))
        return;

    // A range index slices an array or a slice, which fnCallArrIndex does. Any
    // other receiver is refused here, before its '[]' method could be handed the
    // range's two ends as though they were two indices.
    if ((node->flags & FlagRange) && !fnCallRangeReceiver(objtype)) {
        // Borrowed, the receiver is the borrow of what the pointer points at
        INode *held = node->objfn;
        if (held->tag == BorrowTag && ((RefNode *)held)->vtexp->tag == DerefTag)
            held = ((StarNode *)((RefNode *)held)->vtexp)->vtexp;
        errorMsgNode((INode*)node, ErrorBadIndex,
            iexpGetTypeDcl(held)->tag == PtrTag
                ? "A slice of part of what a pointer points at is not implemented; mem.sliceFromParts makes one"
                : fnCallTextOf(iexpGetTypeDcl(held)) != NULL
                ? "A range of text makes a part of it only when borrowed, as &s[a..<b]: the text itself has no size to hold by value"
                : "A range may only index an array or a slice");
        node->vtype = errorType;
        return;
    }

    // A tuple's element numbered through a reference or pointer
    if (fnCallLowerRefIntField(node, objtype))
        return;

    // 'x[i] = v', the index in set position (assignTypeCheck): a type that
    // declares '&[]' sets through the element's mutable borrow, as '&mut x[i]'
    // would reach it, and the assignment stores through it
    if (fnCallIsSetIndex(node) && (node->flags & FlagIndex) && !(node->flags & (FlagBorrow | FlagRange))
        && node->methfld == NULL) {
        INode *held = objtype->tag == RefTag ? itypeGetTypeDcl(((RefNode *)objtype)->vtexp) : objtype;
        INode *refindex = held->tag == StructTag
            ? aliasDclResolve(iNsTypeFindFnField((INsTypeNode*)held, refIndexName)) : NULL;
        if (refindex && (refindex->tag == FnDclTag || refindex->tag == FnOverloadDclTag))
            node->flags |= FlagBorrow;
    }

    // Dispatch for correct handling based on the type of the object
    int ownerread = 0;
dispatch:
    if (fnCallLowerArrayHash(pstate, node))
        return;
    switch (objtype->tag) {
    // Pure function call
    case FnSigTag:
        fnCallFnSigTypeCheck(pstate, node); break;

    // Types expecting method call or field access
    case StructTag:
    case IntNbrTag:
    case UintNbrTag:
    case FloatNbrTag:
        // Fill in empty methfld with '()', '[]' or '&[]' based on parser flags
        if (node->methfld == NULL)
            node->methfld = (INode*)newMemberUseNode(fnCallImplicitName(node, objtype));
        // Lower to a field access or function call
        if (fnCallLowerMethod(pstate, node) == 0) {
            errorMsgNode((INode*)node, ErrorNoMeth,
                "No method/field named %s found that matches the call's arguments.",
                &((NameUseNode*)node->methfld)->namesym->namestr);
        }
        break;

    // SIMD vector type: indexed for a lane, else its operators and methods
    case VectorTag:
        if (node->flags & FlagIndex)
            fnCallArrIndex(node);
        else {
            if (node->methfld == NULL)
                node->methfld = (INode*)newMemberUseNode(fnCallImplicitName(node, objtype));
            if (fnCallLowerMethod(pstate, node) == 0)
                errorMsgNode((INode*)node, ErrorNoMeth,
                    "No method/field named %s found that matches the call's arguments.",
                    &((NameUseNode*)node->methfld)->namesym->namestr);
        }
        break;

    // Tuple type
    case TTupleTag:
        if (fnCallIsValueCompare(opname) && node->args && node->args->used == 1)
            fnCallLowerTupleCompare(pstate, node);
        else if (fnCallLowerIntField(node) == 0)
            errorMsgNode((INode*)node, ErrorNoMeth, "Invalid expression on a tuple");
        break;

    // Array type
    case ArrayTag:
        if (node->flags & FlagIndex)
            fnCallArrIndex(node);  // indexing or borrowed ref to index
        else if (fnCallIsValueCompare(opname) && fnCallArrayAsSlice(pstate, node))
            ;
        else if (fnCallIsValueCompare(opname) && node->args && node->args->used == 1
            && iexpGetTypeDcl(nodesGet(node->args, 0))->tag == ArrayTag)
            fnCallLowerArrayCompare(pstate, node);
        else if (fnCallLowerArrayLen(nodep, objtype))
            ;
        else if (fnCallLowerSliceMethod(pstate, node))
            ;
        else
            errorMsgNode((INode*)node, ErrorNoMeth, "Invalid operation on an array.");
        break;

    // Array reference
    case ArrayRefTag:
        if (node->flags & FlagIndex)
            fnCallArrIndex(node);
        else if (fnCallIsValueCompare(opname))
            fnCallLowerSliceCompare(pstate, node);
        else if (node->methfld && fnCallLowerPtrMethod(node, arrayRefType))
            ;
        else if (fnCallLowerSliceMethod(pstate, node))
            ;
        else
            errorMsgNode((INode*)node, ErrorNoMeth, "Invalid operation on an array ref.");
        break;

    // Regular reference
    case RefTag: {
        INode *objdereftype = itypeGetTypeDcl(((RefNode *)objtype)->vtexp);

        // A key reaches nothing on its own: no method, field, index or value
        // comparison through it. Only '===' asks of it, which place it names.
        if (lifeIsKey(objtype) && opname != sameName && opname != notSameName) {
            lifeKeyAccessError((INode*)node, objtype);
            node->vtype = errorType;
            break;
        }

        // Handle calling a function-by-ref (only callable using parens)
        if (objdereftype->tag == FnSigTag && !node->methfld) {
            if ((node->flags & FlagIndex))
                errorMsgNode((INode*)node, ErrorNoMeth, "Invalid operation on a function reference.");
            else
                fnCallFnSigTypeCheck(pstate, node);
        }

        // Handle indexing an array
        else if ((node->flags & FlagIndex) && (objdereftype->tag == ArrayTag || objdereftype->tag == ArrayDerefTag
            || objdereftype->tag == VectorTag))
            fnCallArrIndex(node);

        // Handle method call to some other type
        else {
            // Fill in empty methfld with '()', '[]' or '&[]' based on parser flags
            if (node->methfld == NULL)
                node->methfld = (INode*)newMemberUseNode(fnCallImplicitName(node, objdereftype));
            if (fnCallIsValueCompare(opname))
                fnCallLowerRefCompare(pstate, node);
            else if (fnCallLowerPtrMethod(node, refType) == 0) {
                // Lower to a field access or function call, dereferencing the receiver
                // where that is what the selected method wants. fnCallLowerMethod cannot
                // answer 0 here, having already been told the deref type supports methods.
                if (isMethodType(objdereftype)) {
                    if (fnCallLowerTraitMethod(pstate, node, objdereftype) == 0)
                        fnCallLowerMethod(pstate, node);
                }
                else if (objdereftype->tag == PtrTag) {
                    // A pointer has no '<-' (nor any operator it does not declare): the
                    // call is refused as the missing method it is, not left unlowered
                    if (fnCallLowerPtrMethod(node, ptrType) == 0 && node->methfld
                        && isNameUseNode(node->methfld)) {
                        errorMsgNode((INode*)node, ErrorNoMbr, "Method or field `%s` not found.",
                            &((NameUseNode*)node->methfld)->namesym->namestr);
                        node->vtype = errorType;
                    }
                }
                else if (objdereftype->tag == ArrayTag && fnCallLowerArrayLen(nodep, objdereftype))
                    ;
                else if (objdereftype->tag == ArrayTag && fnCallLowerSliceMethod(pstate, node))
                    ;
                // A borrow of an owner ('self: &Uni[Node]', a method's receiver form) is
                // read through to the owner, whose value's fields and methods these are
                else if (!ownerread && objdereftype->tag == RefTag
                    && itypeGetTypeDcl(((RefNode*)objdereftype)->region) != borrowRef
                    && isMethodType(itypeGetTypeDcl(((RefNode*)objdereftype)->vtexp))) {
                    derefInject(&node->objfn);
                    objtype = iexpGetTypeDcl(node->objfn);
                    ownerread = 1;
                    goto dispatch;
                }
                // An operator on a borrow of a borrow of a value that copies freely
                // ('&&i64'): read through a level, as the comparisons are, and
                // dispatched again on the borrow it leaves
                else if ((node->flags & FlagOperator) && objdereftype->tag == RefTag
                    && fnCallBorrowReadsThrough(node->objfn)) {
                    derefInject(&node->objfn);
                    objtype = iexpGetTypeDcl(node->objfn);
                    goto dispatch;
                }
                else
                    errorMsgNode((INode*)node, ErrorNoMeth, "Invalid operation on a reference.");
            }
        }
        break;
    }

    // Virtual reference
    case VirtRefTag: {
        // Calling the reference itself calls the trait's '()' method, as it does
        // through a regular reference
        if (node->methfld == NULL && !(node->flags & FlagIndex))
            node->methfld = (INode*)newMemberUseNode(parensName);
        if (fnCallIsValueCompare(opname))
            fnCallRefNoCompare(node, opname, "comparing what two virtual references refer to is not built");
        else if (node->methfld) {
            if (fnCallLowerPtrMethod(node, refType) == 0) {
                node->flags |= FlagVDisp;
                fnCallLowerMethod(pstate, node);
            }
        }
        else
            errorMsgNode((INode*)node, ErrorNoMeth, "Invalid operation on a virtual reference.");
        break;
    }

    // Pointer type
    case PtrTag: {
        INode *objdereftype = ((StarNode *)objtype)->vtexp;
        if (node->flags & FlagIndex)
            fnCallArrIndex(node);
        else if (node->methfld) {
            // A pointer's own operators first, then the value type's fields and named
            // methods, reaching a value receiver by dereferencing the pointer. An
            // operator the pointer does not declare stops here rather than reaching
            // the value's; fnCallLowerMethod is what refuses it.
            if (fnCallLowerPtrMethod(node, ptrType) == 0 && fnCallLowerMethod(pstate, node) == 0)
                errorMsgNode((INode*)node, ErrorNoMeth, "Invalid operation on a pointer.");
        }
        else if (objdereftype->tag == FnSigTag)
            fnCallFnSigTypeCheck(pstate, node);
        else
            errorMsgNode((INode*)node, ErrorNoMeth, "Invalid operation on a pointer.");
        break;
    }

    default:
        // A type that was refused where it was written (a generic named with
        // no arguments) has said so; its uses do not say it again
        if (objtype != errorType)
            errorMsgNode((INode*)node->objfn, ErrorNoMeth, "This type does not support calls or field access.");
        node->vtype = errorType;
    }

    // A comparison with an empty variant is the test of its tag
    // (fnCallLowerEnumTagTest), standing where the call, or the '!' of it, stood
tagtested:
    if (fnCallTagTestFor == node) {
        if (derivedne)
            derivedne->lexp = fnCallTagTest;
        else
            *((INode**)nodep) = fnCallTagTest;
        fnCallTagTestFor = NULL;
        fnCallTagTest = NULL;
    }

    // '!' takes a bool, which a '==' returning anything else reaches through
    // isTrue. A '==' that selected nothing has been reported, and the '!' carries
    // that on rather than earning a second diagnostic.
    if (derivedne) {
        if (node->vtype == unknownType || node->vtype == errorType)
            derivedne->vtype = errorType;
        else if (!iexpCoerceCondition(pstate, &derivedne->lexp))
            errorMsgNode((INode*)node, ErrorInvType, "Conditional expression must be coercible to boolean value.");
    }
}

// Do data flow analysis for fncall node (only real function calls)
void fnCallFlow(FlowState *fstate, FnCallNode **nodep) {
    // Handle function call aliasing
    FnCallNode *node = *nodep;
    INode **argsp;
    uint32_t cnt;
    uint16_t inflight = fstate->inflightcnt;
    uint8_t keep = flowGateOperandsKeep(fstate);
    // A call type check gave up on without a diagnostic of its own, because what
    // it reads failed elsewhere -- a field of a value returned by a function
    // whose signature failed -- passes this function's flow gate but was never
    // lowered: a field access still has no arguments. The failure was reported
    // where it happened, and generation will not run.
    if (node->vtype == errorType)
        return;
    // A method called on an init's 'self' reaches through it (flowNewSelf),
    // and so does an actor's 'selfactor' made from it (Counter.self', which
    // reads only where the state is: an actor's init sends through it)
    INode *callee = isNameUseNode(node->objfn) ? ((NameUseNode*)node->objfn)->dclnode : NULL;
    int method = callee && callee->tag == FnDclTag
        && ((callee->flags & FlagMethFld) || actorOfSelfFn((FnDclNode*)callee));
    // A call through a variable holding a function reference reads that variable
    // first, so one never given a value is refused as any other use of it is
    if (callee && callee->tag == VarDclTag)
        nameuseFlow(fstate, (NameUseNode**)&node->objfn);
    for (nodesFor(node->args, cnt, argsp)) {
        flowGateOperandNext(fstate, *argsp);
        if (method && cnt == node->args->used && flowNewSelf(*argsp))
            flowNewSelfThrough(fstate, argsp);
        else
            flowLoadValue(fstate, argsp);
        flowHandleMoveOrCopyLast(argsp);  // Argument values are moved or copied
        flowGateOperand(fstate, *argsp);
    }
    flowGateOperandsEnd(fstate, inflight, keep);
    flowGateCall(fstate, node->args);
    flowGateShape(fstate, node);
    flowGateLent(fstate, node);
    flowGateHeld(fstate, node->args, 1);
    // An '&imm x[i]' made from a '[]' that does not say 'imm' is proved by the loan walk
    // (pwImmIndexCheck), so the function is walked
    if ((node->flags & FlagIndex) && node->vtype && node->vtype != errorType && isNameUseNode(node->objfn)) {
        INode *rt = iexpGetTypeDcl((INode*)node);
        INode *ifn = ((NameUseNode*)node->objfn)->dclnode;
        if (rt->tag == RefTag && itypeGetTypeDcl(((RefNode*)rt)->perm) == (INode*)immPerm
                && ifn && ifn->tag == FnDclTag && ((FnDclNode*)ifn)->vtype && ((FnDclNode*)ifn)->vtype->tag == FnSigTag) {
            INode *sigret = itypeGetTypeDcl(((FnSigNode*)((FnDclNode*)ifn)->vtype)->rettype);
            if (sigret->tag == RefTag && itypeGetTypeDcl(((RefNode*)sigret)->perm) != (INode*)immPerm)
                fstate->gate |= FlowGateStore;
        }
    }
    // Where this walk is a module's 'init', what a function of the module it
    // calls reads counts as read here
    modInitCall(fstate, node);
    // A type parameter's ''static' bound may make an argument passed by value
    // global, which no type of it shows: what it carries is the loan walk's
    // to check (pwStaticArgs)
    if (lifeStaticBoundSeen && flowGateOpen(fstate, FlowGateStore) && node->args && node->args->used) {
        FnSigNode *sig = (FnSigNode*)iexpGetDerefTypeDcl(node->objfn);
        if (sig->tag == FnSigTag && sig->lifestatic)
            fstate->gate |= FlowGateStore;
    }
}

// Perform data flow analysis on array index node
// A reference to a fixed-size array and a slice are indexed without a
// dereference being injected, so the element is read through the reference here
void fnCallArrIndexFlow(FlowState *fstate, FnCallNode **node) {
    flowLoadThroughRef(fstate, &(*node)->objfn);
    // Every index is read: each dimension's, or a range's start and end
    flowIndexArgs(fstate, *node);
}

// Perform data flow analysis on field access node
// A plain reference had a dereference injected, which derefFlow reads through;
// a virtual reference did not, so the field is read through it here
void fnCallFldAccessFlow(FlowState *fstate, FnCallNode **node) {
    flowLoadThroughRef(fstate, &(*node)->objfn);
}

