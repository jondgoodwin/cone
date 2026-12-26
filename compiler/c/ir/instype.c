/** Shared logic for namespace-based types
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "ir.h"

#include <stdio.h>
#include <string.h>
#include <stdarg.h>

// Initialize common fields
void iNsTypeInit(INsTypeNode *type, int nodecnt) {
    nodelistInit(&type->nodelist, nodecnt);
    namespaceInit(&type->namespace, nodecnt);
    type->dropfn = NULL;
    // type->subtypes = newNodes(0);
}

// Bind a static function or method to its unique concrete name and, when it
// declares an overload name, to that name's separate FnOverloadDclNode.
// Two functions/methods declaring the same concrete name are a duplicate name error.
void iNsTypeAddFnDict(INsTypeNode *type, FnDclNode *fnnode) {
    INode *prior = namespaceAdd(&type->namespace, fnnode->namesym, (INode*)fnnode);
    if (prior != NULL && prior->tag == MacroDclTag)
        macroMixedRefused((INode*)fnnode, prior);
    else if (prior != NULL)
        errorMsgNode((INode*)fnnode, ErrorDupName,
            "Duplicate name %s: every function/method needs its own name.", &fnnode->namesym->namestr);

    if (fnnode->overloadsym == NULL)
        return;

    // The overload name binds to its own node, holding every candidate declared for it
    INode *binding = namespaceFind(&type->namespace, fnnode->overloadsym);
    if (binding == NULL) {
        FnOverloadDclNode *overloadnode = newFnOverloadDclNode(fnnode->overloadsym);
        inodeLexCopy((INode*)overloadnode, (INode*)fnnode);
        fnOverloadDclAdd(overloadnode, fnnode);
        namespaceSet(&type->namespace, fnnode->overloadsym, (INode*)overloadnode);
        return;
    }
    if (binding->tag != FnOverloadDclTag) {
        errorMsgNode((INode*)fnnode, ErrorOverloadClash,
            "Overload name %s is already declared as something that is not an overload name.",
            &fnnode->overloadsym->namestr);
        return;
    }
    fnOverloadDclAdd((FnOverloadDclNode*)binding, fnnode);
}

// Add a function/method to type's dictionary and owned list.
// The type becomes the function's owner, also when the function is a clone:
// a generic instance's methods are owned by the instance, and a trait default
// inherited by an implementing type is owned by that type, not the trait.
void iNsTypeAddFn(INsTypeNode *type, FnDclNode *fnnode) {
    NodeList *mnodes = &type->nodelist;
    nodelistAdd(mnodes, (INode*)fnnode);
    // Join before binding: fnOverloadDclAdd reads the DclPrivate bit the join writes
    dclInfoJoin((INode*)fnnode, (INode*)type);
    iNsTypeAddFnDict(type, fnnode);
}

// Add a macro to type's dictionary and owned list. It shares the one namespace
// with fields and methods, so it duplicates anything already bound there, except
// another macro: macros declared under one name in one type form a set, the
// first bound to the name and the rest chained after it (macroSetAdd). A macro
// beside a function of its name is refused, since a set holds all macros or all
// functions. A macro leaves no symbol behind, so there is no owner to record.
void iNsTypeAddMacro(INsTypeNode *type, MacroDclNode *macro) {
    nodelistAdd(&type->nodelist, (INode*)macro);
    if (macro->flags & FlagMethFld)
        macroMethodNameNote(macro->namesym);
    INode *prior = namespaceAdd(&type->namespace, macro->namesym, (INode*)macro);
    if (prior == NULL)
        return;
    if (prior->tag == MacroDclTag)
        macroSetAdd((MacroDclNode*)prior, macro);
    else if (prior->tag == FnDclTag)
        macroMixedRefused((INode*)macro, prior);
    else
        errorMsgNode((INode*)macro, ErrorDupName,
            "Duplicate name %s: a macro shares its type's namespace with fields and methods.", &macro->namesym->namestr);
}

// Add a static variable to type's dictionary and owned list. It shares the one
// namespace with fields, methods and macros. The type is its owner, so its
// symbol is spelled after the type, and a generic instance's static is the
// instance's own, since the instance is a clone with a list of its own.
void iNsTypeAddStatic(INsTypeNode *type, VarDclNode *var) {
    nodelistAdd(&type->nodelist, (INode*)var);
    dclInfoJoin((INode*)var, (INode*)type);
    var->flowtempflags |= VarInitialized;   // Holds a valid value from the start, as a global does
    if (namespaceAdd(&type->namespace, var->namesym, (INode*)var) != NULL)
        errorMsgNode((INode*)var, ErrorDupName,
            "Duplicate name %s: a static shares its type's namespace with fields and methods.", &var->namesym->namestr);
}

// Add a named constant to type's dictionary and owned list. It shares the one
// namespace with fields, methods and statics. It holds no storage and has no
// symbol: every use is the literal it folds to. The type is its owner, so its
// initializer is checked under the type's walk when a use reaches it first.
void iNsTypeAddConst(INsTypeNode *type, ConstDclNode *cdcl) {
    nodelistAdd(&type->nodelist, (INode*)cdcl);
    cdcl->owner = (INode*)type;
    if (namespaceAdd(&type->namespace, cdcl->namesym, (INode*)cdcl) != NULL)
        errorMsgNode((INode*)cdcl, ErrorDupName,
            "Duplicate name %s: a const shares its type's namespace with fields, methods and statics.", &cdcl->namesym->namestr);
}

// Find the named node (could be method or field)
// Return the node, if found or NULL if not found
INode *iNsTypeFindFnField(INsTypeNode *type, Name *name) {
    // A member read of an instance decides first which of its members exist,
    // where their 'where' waited on an argument's layout
    if (type->tag == StructTag && ((StructNode*)type)->latewhere)
        genericLateWhereNow((StructNode*)type);
    INode *found = namespaceFind(&type->namespace, name);
    // What finds a method by name reads its signature, and a generic method of an
    // instance copied without one (fnbody.h, fnSigFill) would answer "none" to a
    // guard on a NULL 'vtype'. So a method found is filled; a field has none to
    if (found && found->tag == FnDclTag)
        fnSigDemand((FnDclNode*)found);
    else if (found && found->tag == FnOverloadDclTag) {
        INode **cp;
        uint32_t cnt;
        for (nodesFor(((FnOverloadDclNode*)found)->overloads, cnt, cp)) {
            if ((*cp)->tag == FnDclTag)
                fnSigDemand((FnDclNode*)*cp);
        }
    }
    return found;
}

// Point 'candidatesp' at the ordered method candidates a namespace binding declares,
// returning how many there are. Returns 0 when the binding declares no method.
static uint32_t iNsTypeCandidates(INode **bindingp, INode ***candidatesp) {
    INode *binding = *bindingp;
    // A folded method's binding is an alias; the candidates are its target's.
    // This is the one place overload selection reads a binding, so resolving
    // here serves every caller: a method call, a trait requirement, a vtable slot.
    while (binding && binding->tag == AliasDclTag) {
        bindingp = &((NameUseNode*)((AliasDclNode*)binding)->target)->dclnode;
        binding = *bindingp;
    }
    if (binding == NULL)
        return 0;
    // Every caller reads the candidates' signatures, so a generic method copied
    // without its signature (fnbody.h, fnSigFill) is filled here
    if (binding->tag == FnDclTag) {
        fnSigDemand((FnDclNode*)binding);
        *candidatesp = bindingp;
        return 1;
    }
    if (binding->tag == FnOverloadDclTag) {
        Nodes *overloads = ((FnOverloadDclNode*)binding)->overloads;
        if (overloads->used == 0)
            return 0;
        INode **cp;
        uint32_t cnt;
        for (nodesFor(overloads, cnt, cp)) {
            if ((*cp)->tag == FnDclTag)
                fnSigDemand((FnDclNode*)*cp);
        }
        *candidatesp = &nodesGet(overloads, 0);
        return overloads->used;
    }
    return 0;
}

// The number type, other than bool, that some method candidate declares for the
// parameter after 'self' numbered 'argi', or NULL when none does. It names what
// a bool argument there was wanted as, once no candidate accepted the call.
INode *iNsTypeNumberParm(INode *binding, uint32_t argi) {
    INode **candidatep;
    uint32_t cnt = iNsTypeCandidates(&binding, &candidatep);
    while (cnt--) {
        Nodes *parms = ((FnSigNode *)((FnDclNode *)*candidatep++)->vtype)->parms;
        if (argi + 1 >= parms->used)
            continue;
        INode *parmtype = iexpGetTypeDcl(nodesGet(parms, argi + 1));
        if (isNbr(parmtype) && parmtype != (INode*)boolType)
            return parmtype;
    }
    return NULL;
}

// The parameter some candidate declares as a borrow at position 'parmi' of its
// signature (self counts as 0), where 'arg' is a value of the borrowed type T (a
// number literal with no suffix where T is a number) that the compiler does not
// lend (borrowLendMatches: a '&mut', say), or NULL when none does. It names why a
// value was refused where a borrow is wanted.
INode *iNsTypeBorrowParm(INode *binding, uint32_t parmi, INode *arg) {
    INode *argtype = iexpGetTypeDcl(arg);
    INode **candidatep;
    uint32_t cnt = iNsTypeCandidates(&binding, &candidatep);
    if (argtype->tag == RefTag || argtype->tag == PtrTag || argtype->tag == ArrayRefTag)
        return NULL;
    while (cnt--) {
        FnDclNode *cand = (FnDclNode *)*candidatep++;
        if (cand->tag != FnDclTag || cand->vtype == NULL || cand->vtype->tag != FnSigTag)
            continue;
        Nodes *parms = ((FnSigNode *)cand->vtype)->parms;
        if (parmi >= parms->used)
            continue;
        INode *parm = nodesGet(parms, parmi);
        INode *parmtype = iexpGetTypeDcl(parm);
        if (parmtype->tag != RefTag)
            continue;
        INode *held = itypeGetTypeDcl(((RefNode*)parmtype)->vtexp);
        if (!borrowLendMatches(arg, parmtype)
            && (itypeIsSame(held, argtype) || (litIsUntypedNumber(arg) && isNbr(held))))
            return parm;
    }
    return NULL;
}

// The first two candidates the last ambiguous selection found viable
FnDclNode *iNsTypeAmbiguous[2];

// Find the one method candidate that accepts the call's receiver and arguments.
// Every candidate is tested, using a viability test that never alters the call.
// No candidate wins for being an exact rather than a coercible match, for needing
// fewer coercions, or for being declared first (the one exception, a plain value
// wrapped into an Option, is iNsTypeFindMethod's): the caller resolves an ambiguity
// by using a concrete name or by converting its arguments.
static FnDclNode *iNsTypeFindMethodPass(INode *binding, INode **self, Nodes *args, enum OverloadMatch *status) {
    INode **candidatep;
    uint32_t cnt = iNsTypeCandidates(&binding, &candidatep);

    FnDclNode *found = NULL;
    *status = OverloadNone;
    iNsTypeAmbiguous[0] = iNsTypeAmbiguous[1] = NULL;
    while (cnt--) {
        FnDclNode *methnode = (FnDclNode *)*candidatep++;
        // A generic candidate (bound only by function signatures) is judged
        // by its arguments' types, as it has no checked signature of its own
        if (methnode->genericinfo ? !genericOverloadViable(methnode, self, args, 0)
            : !fnSigViableCall((FnSigNode *)methnode->vtype, self, args))
            continue;
        if (found) {
            iNsTypeAmbiguous[0] = found;
            iNsTypeAmbiguous[1] = methnode;
            *status = OverloadAmbiguous;
            return NULL;
        }
        found = methnode;
        *status = OverloadUnique;
    }
    return found;
}

// A call that no candidate takes is asked again with a string literal also
// lent as a temporary to a '&T' where T declares 'fromLiteral'
// (slitBorrowFallback): the conversion never competes with a candidate that
// takes the literal as it is. The same holds for a plain value wrapped into an
// Option's 'Some' (iexpOptWrapOff): the first look has the wrap off, and the wrap
// joins only when no candidate took the call as written. Last of all, a plain
// value is lent to a '&T' parameter (borrowLendMatches). This is overload
// resolution's one ranking rule.
FnDclNode *iNsTypeFindMethod(INode *binding, INode **self, Nodes *args, enum OverloadMatch *status) {
    int wrapwas = iexpOptWrapOff;
    iexpOptWrapOff = 1;
    FnDclNode *first = iNsTypeFindMethodPass(binding, self, args, status);
    iexpOptWrapOff = wrapwas;
    if (first || *status != OverloadNone)
        return first;
    FnDclNode *found = iNsTypeFindMethodPass(binding, self, args, status);
    if (found || *status != OverloadNone || !slitAnyText(self, args))
        return found;
    slitBorrowFallback(1);
    found = iNsTypeFindMethodPass(binding, self, args, status);
    slitBorrowFallback(0);
    return found;
}

// Find the one pointer/reference method candidate that accepts the passed arguments.
// A unary method matches on arity alone. A binary method requires an acceptable
// second argument: pointer/reference parameters must be the same type as self,
// and any other parameter type must accept the argument through a permitted coercion.
// Nothing is inserted into the call: argument finalization happens after selection.
FnDclNode *iNsTypeFindPtrMethod(INode *binding, Nodes *args, enum OverloadMatch *status) {
    INode **candidatep;
    uint32_t cnt = iNsTypeCandidates(&binding, &candidatep);

    FnDclNode *found = NULL;
    *status = OverloadNone;
    iNsTypeAmbiguous[0] = iNsTypeAmbiguous[1] = NULL;
    while (cnt--) {
        FnDclNode *methnode = (FnDclNode *)*candidatep++;
        Nodes *parms = ((FnSigNode *)methnode->vtype)->parms;
        if (parms->used != args->used)
            continue;
        // Unary method matches on arity alone
        // Binary methods need to ensure acceptable second argument
        if (args->used > 1) {
            INode *parm1type = iexpGetTypeDcl(nodesGet(parms, 1));
            INode *arg1type = iexpGetTypeDcl(nodesGet(args, 1));
            if (parm1type->tag == PtrTag || parm1type->tag == RefTag || parm1type->tag == ArrayRefTag) {
                // When pointers are involved, we want to ensure they are the same type.
                // These compiler-declared signatures are deliberately generic over the
                // region, permission and value type, so no real pointer/reference/slice
                // matches one by coercion -- comparing the two arguments to each other is
                // what selects the candidate. ArrayRefTag belongs here for the same
                // reason the other two do; without it, slice '==' and '!=' were declared
                // and unreachable.
                if (!itypeIsSame(arg1type, iexpGetTypeDcl(nodesGet(args, 0))))
                    continue;
            }
            else {
                if (iexpMatches(&nodesGet(args, 1), parm1type, Coercion) == NoMatch)
                    continue;
            }
        }
        if (found) {
            *status = OverloadAmbiguous;
            return NULL;
        }
        found = methnode;
        *status = OverloadUnique;
    }
    return found;
}

// Find the method that meets the requirement 'matchmeth' (except for self)
// 'binding' is the namespace's binding for the method's name
// return NULL if none, or if more than one candidate matches
//
// A candidate of the requirement's exact signature is the one that meets it. Only
// where the name has none is a candidate whose signature is a subtype of the
// requirement's looked for (fnSigVrefMeets): parameters that are supertypes of
// the requirement's, a result that is a subtype of its. So a requirement some
// candidate met before is still met by that one, whatever else the name declares.
FnDclNode *iNsTypeFindVrefMethod(INode *binding, FnDclNode *matchmeth, INode *selftype) {
    for (int loose = 0; loose <= 1; ++loose) {
        INode **candidatep;
        uint32_t cnt = iNsTypeCandidates(&binding, &candidatep);

        // Look through every candidate the name declares for the sole match
        FnDclNode *found = NULL;
        while (cnt--) {
            FnDclNode *methnode = (FnDclNode *)*candidatep++;
            // A generic method does not meet a requirement that is not generic: it
            // is a family of methods, not the one the requirement asks for, and its
            // signature is written in type parameters that are not types
            if (methnode->genericinfo && !matchmeth->genericinfo)
                continue;
            // Two generic methods meet where their type parameters agree by place
            // and bound, names aside
            int sameparms = methnode->genericinfo && matchmeth->genericinfo
                && methnode->genericinfo->parms->used == matchmeth->genericinfo->parms->used;
            if (methnode->genericinfo && matchmeth->genericinfo && !sameparms)
                continue;
            // Saved and restored, not cleared: a compare reached from inside another
            // (nothing known today does) must leave the outer one's lists standing
            Nodes *previmpl, *prevreq;
            fnSigGenericParms(sameparms ? methnode->genericinfo->parms : NULL,
                sameparms ? matchmeth->genericinfo->parms : NULL, &previmpl, &prevreq);
            int met = loose ? fnSigVrefMeets((FnSigNode*)methnode->vtype, (FnSigNode*)matchmeth->vtype, selftype)
                            : fnSigVrefEqual((FnSigNode*)methnode->vtype, (FnSigNode*)matchmeth->vtype, selftype);
            fnSigGenericParms(previmpl, prevreq, NULL, NULL);
            if (!met)
                continue;
            if (found)
                return NULL;
            found = methnode;
        }
        if (found)
            return found;
    }
    return NULL;
}

// Where no candidate meets the requirement 'matchmeth': does one differ from it
// in nothing but a value held by value that is not one layout? The same test as
// iNsTypeFindVrefMethod's loose reading, asked for its one refusal.
int iNsTypeVrefLayoutDiff(INode *binding, FnDclNode *matchmeth, INode *selftype, struct FnSigLayoutDiff *diff) {
    INode **candidatep;
    uint32_t cnt = iNsTypeCandidates(&binding, &candidatep);
    while (cnt--) {
        FnDclNode *methnode = (FnDclNode *)*candidatep++;
        if (methnode->genericinfo && !matchmeth->genericinfo)
            continue;
        if (fnSigLayoutDiff((FnSigNode*)methnode->vtype, (FnSigNode*)matchmeth->vtype, selftype, ReceiverBoth, 0, diff))
            return 1;
    }
    return 0;
}

// One position of a number method meeting a trait's requirement: the requirement
// names the number type, 'Self', or the trait itself (a receiver), held directly
// or through any reference; the number's method holds the number by value.
static int iNsTypeNumberPosMeets(INode *req, INode *implty, INode *nbr, INode *trait) {
    // the number's method holds the number by value, or reads it through a reference
    INode *impldcl = itypeGetTypeDcl(implty);
    if (impldcl->tag == RefTag)
        impldcl = itypeGetTypeDcl(((RefNode*)impldcl)->vtexp);
    if (impldcl != nbr)
        return 0;
    for (int depth = 0; depth < 4; ++depth) {
        if (isNameUseNode(req) && ((NameUseNode*)req)->namesym == selfTypeName)
            return 1;
        INode *dcl = itypeGetTypeDcl(req);
        if (dcl == nbr || dcl == trait)
            return 1;
        if (dcl->tag != RefTag)
            return 0;
        req = ((RefNode*)dcl)->vtexp;
    }
    return 0;
}

// Does a number type's built-in method meet the trait method 'req'? The number's
// methods take the number by value, where a trait must write 'Self' behind a
// reference (a trait cannot hold it by value, Error 1069), so a requirement's
// '&Self' is met by the number held by value: the number is Copy, the call reads
// the referent. 'binding' is the number namespace's binding for the method's name.
int iNsTypeNumberMeets(INode *binding, FnDclNode *req, INode *nbr, INode *trait) {
    INode **candidatep;
    uint32_t cnt = iNsTypeCandidates(&binding, &candidatep);
    FnSigNode *reqsig = (FnSigNode*)req->vtype;
    int found = 0;
    while (cnt--) {
        FnDclNode *methnode = (FnDclNode *)*candidatep++;
        if (methnode->genericinfo)
            continue;
        FnSigNode *sig = (FnSigNode*)methnode->vtype;
        if (sig->parms->used != reqsig->parms->used)
            continue;
        int ok = (itypeIsSame(reqsig->rettype, sig->rettype)
            || iNsTypeNumberPosMeets(reqsig->rettype, sig->rettype, nbr, trait));
        INode **reqp = &nodesGet(reqsig->parms, 0);
        INode **implp = &nodesGet(sig->parms, 0);
        for (uint32_t i = 0; ok && i < sig->parms->used; ++i)
            ok = iNsTypeNumberPosMeets(((IExpNode*)reqp[i])->vtype, ((IExpNode*)implp[i])->vtype, nbr, trait);
        if (!ok)
            continue;
        if (found)
            return 0;
        found = 1;
    }
    return found;
}
