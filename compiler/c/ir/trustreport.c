/** The report of unconstrained operations ('conec --report-trust')
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "ir.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// After type checking, one line per site outside every 'trust' where the program
// does what the compiler cannot check, printed as
//     <kind> <file>:<line> <enclosing function or type> [<what>]
// Kinds:
//   deref             reading, writing, indexing or reaching a field through a raw pointer
//   ref-from-ptr      a reference or slice made from a raw pointer ('as', '&*p', mem.sliceFromParts*)
//   intrinsic         a call to an intrinsic the registry marks "needs trust"
//   extern            a call to an unvouched 'extern', taking one's address, or
//                     reading or writing an unvouched 'extern' global
//   reinterpret       a written 'as' that reinterprets and is not a coercion, an owner
//                     or a reference made from a number among them
//   reinterpret-text  one that makes a text reference ('&str') of another reference
//   needstrust        a call to, or the taking as a value of, a function marked '@needstrust'
//                     (its own body is not trusted)
//   promise           a struct declaring Sendable or Shareable that the compiler could not
//                     conclude itself from the struct's own fields, and that no 'is trust'
//                     or 'trust' vouches for. The line names the type and the marker
//   provable          for information, no site: a declared Sendable or Shareable the
//                     compiler would conclude itself, which needs no 'trust'
// A closure's site names the function the closure is written in. A generic
// template also prints 'generic <file>:<line> <name> [<instances>]', which is
// no site. It refuses nothing and changes nothing; it reads the checked tree.
//
// 'trust' is lexical, so what it covers is a range of source text the parser
// records (trustAddRange). A node is covered where its text starts in a range
// (trustCovers): a closure's body, a generic's or macro's own text, and never a
// caller's arguments spliced into a macro, which keep the caller's positions.
//
// A generic is analysed only as instances, so its body is read from them; a
// site is kept once by its text, which every instance of one template shares
// (an instance keeps the template's source position and name).
//
// Not reported, because a pointer does no harm until it reaches memory: the
// expressions of pointer type that are not themselves a site (making, storing,
// passing, returning, comparing a pointer, pointer arithmetic, casts between
// pointer types). They are only counted, once per source position, as
// 'unreported-pointer-operations'.

// Text the compiler generates (an actor's handle and dispatch, a generator's
// constructor, an enum's supplied methods) is covered whole, as its own: it holds
// unconstrained operations no user wrote or could write 'trust' over. What a
// user wrote that such text repeats is checked where the user wrote it.

// The text each 'trust' covers. Each source is read into a buffer of its own,
// which is never freed or reused (lexNew), so a range names its file by where
// it lies, an include file's text among them
typedef struct { char *start, *end; } TrustRange;
static TrustRange *trustRanges;
static size_t trustUsed, trustMax;

void trustAddRange(char *start, char *end) {
    if (trustUsed == trustMax) {
        trustMax = trustMax ? trustMax * 2 : 256;
        trustRanges = (TrustRange *)realloc(trustRanges, trustMax * sizeof(TrustRange));
    }
    trustRanges[trustUsed].start = start;
    trustRanges[trustUsed++].end = end;
}

int trustCovers(INode *node) {
    for (size_t i = 0; i < trustUsed; ++i)
        if (node->srcp >= trustRanges[i].start && node->srcp < trustRanges[i].end)
            return 1;
    return 0;
}

typedef struct { char **lines; size_t used, max; } LineSet;
static LineSet sites, ptrops;
static char *curFn = "<module>";
static char *curOwner = NULL;
static INode *suppressed = NULL;    // a deref or index already reported as part of a reference made from a pointer

static void addLine(LineSet *set, char *text) {
    if (set->used == set->max) {
        set->max = set->max ? set->max * 2 : 1024;
        set->lines = (char **)realloc(set->lines, set->max * sizeof(char *));
    }
    set->lines[set->used++] = text;
}

static char *copyText(char *text) {
    size_t len = strlen(text) + 1;
    char *copy = (char *)malloc(len);
    memcpy(copy, text, len);
    return copy;
}

static char *spellFile(INode *node) {
    static char buf[1024];
    char *url = (node->lexer && node->lexer->url) ? node->lexer->url : "?";
    size_t i = 0;
    for (; url[i] && i < sizeof(buf) - 1; ++i)
        buf[i] = url[i] == '\\' ? '/' : url[i];
    buf[i] = '\0';
    // Text read from a generated include file is named as the package's source file it was copied
    // from (a line mark, relative to the package's src/); the include file is added after a '#',
    // which says which package it is
    if (node->lexer && (node->lexer->flags & LexLineMarks) && node->lexer->path && i < sizeof(buf) - 2) {
        buf[i++] = '#';
        for (char *p = node->lexer->path; *p && i < sizeof(buf) - 1; ++p)
            buf[i++] = *p == '\\' ? '/' : *p;
        buf[i] = '\0';
    }
    return buf;
}

static char *spellFn(void) {
    static char buf[512];
    if (curOwner)
        snprintf(buf, sizeof(buf), "%s.%s", curOwner, curFn);
    else
        snprintf(buf, sizeof(buf), "%s", curFn);
    return buf;
}

static void report(char *kind, INode *node, char *what) {
    if (trustCovers(node))
        return;
    char text[2048];
    int n = snprintf(text, sizeof(text), "%s %s:%u %s", kind, spellFile(node), (unsigned)node->linenbr, spellFn());
    if (what)
        snprintf(text + n, sizeof(text) - n, " [%s]", what);
    addLine(&sites, copyText(text));
}

static INode *typeOf(INode *exp) {
    if (exp == NULL || !isExpNode(exp) || ((IExpNode*)exp)->vtype == NULL)
        return NULL;
    return itypeGetTypeDcl(((IExpNode*)exp)->vtype);
}

static int isPtrExp(INode *exp) {
    INode *type = typeOf(exp);
    return type && type->tag == PtrTag;
}

// A place reached through a raw pointer: '*p', or 'p[i]'
static int isPtrPlace(INode *node) {
    if (node->tag == DerefTag)
        return isPtrExp(((StarNode*)node)->vtexp);
    if (node->tag == ArrIndexTag)
        return isPtrExp(((FnCallNode*)node)->objfn);
    return 0;
}

static void walk(INode *node);

// A member of a 'unionc', a C-style union: nothing records which one is live
static int isUnionMember(INode *node) {
    if (node->tag != FldAccessTag)
        return 0;
    INode *type = typeOf(((FnCallNode*)node)->objfn);
    if (type && type->tag == RefTag)
        type = itypeGetTypeDcl(((RefNode*)type)->vtexp);
    return type && type->tag == StructTag && ((StructNode*)type)->isunionc;
}

// An assignment's target: writing a union member, or within one, reads nothing
static void walkWritten(INode *lval) {
    if (lval && lval->tag == FldAccessTag)
        walkWritten(((FnCallNode*)lval)->objfn);
    else if (lval && lval->tag == ArrIndexTag && typeOf(((FnCallNode*)lval)->objfn)
        && typeOf(((FnCallNode*)lval)->objfn)->tag == ArrayTag) {
        walkWritten(((FnCallNode*)lval)->objfn);
        Nodes *args = ((FnCallNode*)lval)->args;
        if (args) {
            INode **nodesp;
            uint32_t cnt;
            for (nodesFor(args, cnt, nodesp))
                walk(*nodesp);
        }
    }
    else
        walk(lval);
}

static void walkNodes(Nodes *nodes) {
    if (nodes == NULL)
        return;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(nodes, cnt, nodesp))
        walk(*nodesp);
}

static void walkNodeList(NodeList *list) {
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(list, cnt, nodesp))
        walk(*nodesp);
}

// A generic's line: where its template is, and how many instances this program made
static void reportGeneric(INode *template, char *name, uint32_t instances) {
    char text[2048];
    char *owner = curOwner;
    snprintf(text, sizeof(text), "generic %s:%u %s%s%s [%u]", spellFile(template), (unsigned)template->linenbr,
        owner ? owner : "", owner ? "." : "", name, (unsigned)instances);
    addLine(&sites, copyText(text));
}

static uint32_t walkInstances(GenericInfo *info, INode *template) {
    uint32_t instances = 0;
    if (info->memonodes == NULL)
        return 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(info->memonodes, cnt, nodesp)) {
        nodesp++; cnt--;
        if (*nodesp != template) {
            ++instances;
            walk(*nodesp);
        }
    }
    return instances;
}

// Whether a type holds a raw pointer by value, directly or through a field
static int holdsPointer(INode *type, int depth) {
    if (type != NULL && type->tag == DerefTag)   // '*T' in a template, before it becomes a pointer type
        return 1;
    type = itypeGetTypeDcl(type);
    if (type == NULL || depth > 8)
        return 0;
    if (type->tag == PtrTag)
        return 1;
    if (type->tag == ArrayTag) {
        ArrayNode *arr = (ArrayNode*)type;
        return arr->elems && arr->elems->used > 0 && holdsPointer(nodesGet(arr->elems, 0), depth + 1);
    }
    if (type->tag == StructTag) {
        StructNode *str = (StructNode*)type;
        INode **nodesp;
        uint32_t cnt;
        for (nodelistFor(&str->fields, cnt, nodesp)) {
            if (((FieldDclNode*)*nodesp)->vtype && holdsPointer(((FieldDclNode*)*nodesp)->vtype, depth + 1))
                return 1;
        }
    }
    return 0;
}

// The function a call names, if it is a plain function: the call's callee is its
// name use, or the member of a method call
static FnDclNode *calleeOf(FnCallNode *call) {
    INode *names[2] = { call->objfn, call->methfld };
    for (int i = 0; i < 2; ++i) {
        INode *n = names[i];
        if (n && isNameUseNode(n)) {
            INode *dcl = ((NameUseNode*)n)->dclnode;
            if (dcl && dcl->tag == FnDclTag)
                return (FnDclNode*)dcl;
        }
    }
    return NULL;
}

// A package's function as its generated include file declares it: 'extern' with no body, though the
// package defines it. Only a C-named declaration there is a foreign function.
static int declaredByInclude(INode *node, DclInfo *dclinfo) {
    return node->lexer && (node->lexer->flags & LexLineMarks) && !(dclinfo->facts & DclCName);
}

// A function defined elsewhere that no 'trust' has vouched for
static int unvouchedExternFn(FnDclNode *fn) {
    return (fn->flags & FlagExtern) && fn->value == NULL && !fn->vouched
        && !declaredByInclude((INode*)fn, &fn->dclinfo);
}

// A name used for its value: an unvouched extern function taken as a value,
// which would otherwise escape the call's check, or an unvouched extern global
// read or written
static void walkName(NameUseNode *use) {
    INode *dcl = use->dclnode;
    if (dcl == NULL)
        return;
    char *name = NULL;
    if (dcl->tag == FnDclTag) {
        FnDclNode *fn = (FnDclNode*)dcl;
        // Taken as a value, a function that needs trust is called where no one sees it
        if (fn->needstrust)
            report("needstrust", (INode*)use, fn->namesym ? &fn->namesym->namestr : "?");
        if (unvouchedExternFn(fn))
            name = fn->namesym ? &fn->namesym->namestr : "?";
    }
    else if (dcl->tag == VarDclTag) {
        VarDclNode *var = (VarDclNode*)dcl;
        if ((var->flags & FlagExtern) && !var->vouched && !declaredByInclude(dcl, &var->dclinfo))
            name = &var->namesym->namestr;
    }
    if (name)
        report("extern", (INode*)use, name);
}

static void walkCall(FnCallNode *call) {
    FnDclNode *fn = calleeOf(call);
    if (fn) {
        char *name = fn->namesym ? &fn->namesym->namestr : "?";
        char *trust = intrinsicTrustName(fn);
        if (trust)
            report(strncmp(trust, "sliceFromParts", 14) == 0 || strcmp(trust, "uniArrayFromParts") == 0
                       ? "ref-from-ptr" : "intrinsic", (INode*)call, trust);
        else if (unvouchedExternFn(fn))
            report("extern", (INode*)call, name);
        // (a '@needstrust' extern is both, and a site of each kind)
        if (fn->needstrust)
            report("needstrust", (INode*)call, name);
    }
    // A raw pointer handed where the callee takes a reference is a '*p' whose
    // borrow was folded into the pointer ('(*p)++', a '&mut self' method)
    if (fn && fn->vtype && fn->vtype->tag == FnSigTag && call->args) {
        Nodes *parms = ((FnSigNode*)fn->vtype)->parms;
        for (uint32_t i = 0; i < call->args->used && i < parms->used; ++i) {
            INode *arg = nodesGet(call->args, i);
            INode *parmtype = itypeGetTypeDcl(((VarDclNode*)nodesGet(parms, i))->vtype);
            // (an init's '&new' self is the memory a construction made, nobody's '*p')
            if (isPtrExp(arg) && parmtype && (parmtype->tag == RefTag || parmtype->tag == ArrayRefTag)
                    && !(parmtype->tag == RefTag && itypeGetTypeDcl(((RefNode*)parmtype)->perm) == (INode*)newPerm))
                report("deref", arg, NULL);
        }
    }
    // The callee's own name is not its address taken
    if (!(call->objfn && isNameUseNode(call->objfn) && ((NameUseNode*)call->objfn)->dclnode
            && ((NameUseNode*)call->objfn)->dclnode->tag == FnDclTag))
        walk(call->objfn);
    walkNodes(call->args);
}

// A reference made of a place: '&*p', '&p[i]', '&p.field' through a pointer.
// Only one written: a borrow the compiler made (a method's receiver, 'p[i] += 1')
// is the place's own use, reported as its deref
static void walkBorrow(RefNode *ref) {
    INode *place = ref->vtexp;
    while (place && place->tag == FldAccessTag)
        place = ((FnCallNode*)place)->objfn;
    int written = ref->srcp && ref->srcp[0] == '&' && ref->srcp[1] != '=';
    if (written && place && isPtrPlace(place)) {
        report("ref-from-ptr", (INode*)ref, NULL);
        suppressed = place;
    }
    walk(ref->vtexp);
}

// A reference to text, '&str'
static int isTextRef(INode *type) {
    if (type->tag != RefTag && type->tag != ArrayRefTag)
        return 0;
    INode *body = itypeGetTypeDcl(((RefNode*)type)->vtexp);
    return body && body->tag == StructTag && ((StructNode*)body)->namesym == strTypeName;
}

static void walkCast(CastNode *cast) {
    INode *from = typeOf(cast->exp);
    INode *to = itypeGetTypeDcl(cast->vtype);
    if (from && to && (cast->flags & FlagWrittenAs) && !(cast->flags & FlagConvert)) {
        int toref = to->tag == RefTag || to->tag == ArrayRefTag;
        if (from->tag == PtrTag && toref)
            report("ref-from-ptr", (INode*)cast, NULL);
        else if (from->tag != PtrTag && to->tag != PtrTag) {
            // What the checker takes as a coercion changes no more than a
            // coercion would
            TypeCompare how = itypeMatches(cast->vtype, ((IExpNode*)cast->exp)->vtype, Coercion);
            if (how != EqMatch && how != CastSubtype)
                report(isTextRef(to) && !isTextRef(from) ? "reinterpret-text" : "reinterpret",
                    (INode*)cast, NULL);
        }
    }
    walk(cast->exp);
}

// A function as a site names it, 'Type.method' for a method. A closure's '()'
// is named as the function the closure is written in
static void spellDcl(FnDclNode *fn, char *buf, size_t size) {
    while (fn->closure && fn->closure->within)
        fn = fn->closure->within;
    char *name = fn->namesym ? &fn->namesym->namestr : "?";
    INode *owner = fn->dclinfo.owner;
    if (owner && owner->tag == StructTag && ((StructNode*)owner)->namesym)
        snprintf(buf, size, "%s.%s", &((StructNode*)owner)->namesym->namestr, name);
    else
        snprintf(buf, size, "%s", name);
}

static void walkFn(FnDclNode *fn) {
    char *svfn = curFn;
    char *svowner = curOwner;
    char within[512];
    curFn = fn->namesym ? &fn->namesym->namestr : "?";
    if (fn->closure && fn->closure->within) {
        spellDcl(fn, within, sizeof(within));
        curFn = within;
        curOwner = NULL;
    }
    walk(fn->value);
    curFn = svfn;
    curOwner = svowner;
}

// Does a struct declare a trait? A template's trait list holds the names it was
// written with, an instance's the traits
static int declaresTrait(StructNode *str, StructNode *trait) {
    if (str->traits) {
        INode **traitp;
        uint32_t tcnt;
        for (nodesFor(str->traits, tcnt, traitp))
            if (*traitp == (INode*)trait || itypeGetTypeDcl(*traitp) == (INode*)trait)
                return 1;
    }
    return 0;
}

// A struct declaring Sendable or Shareable, unless 'is trust' or 'trust' vouches for it. A
// declaration is taken at its word, so what its own fields would make of the type without it
// says what the word is worth: where they would make it bound to its thread (or not Shareable)
// the declaration is a promise the compiler cannot check ('promise', a site); where they would
// not, it says only what the compiler concludes itself ('provable', information, no 'trust'
// needed). An instance is left to its template: one whose argument binds a thread is simply not
// Sendable. A template's field of type '*T' is a pointer whatever T is.
static void reportPromises(StructNode *str, char *name) {
    if (str->flags & TraitType)
        return;
    if (str->genericinfo == NULL && itypeInstanceTypeArgs((INode*)str) != NULL)
        return;
    if (str->vouchedis || trustCovers((INode*)str))
        return;
    for (int which = 0; which < 2; ++which) {
        StructNode *trait = which == 0 ? sendableTrait : shareableTrait;
        char *label = which == 0 ? "Sendable" : "Shareable";
        if (!declaresTrait(str, trait))
            continue;
        int promise = which == 0 ? itypeFieldsThreadBound((INode *)str) : itypeFieldsNotShareable((INode *)str);
        if (!promise && which == 0 && str->genericinfo != NULL) {
            INode **nodesp;
            uint32_t cnt;
            for (nodelistFor(&str->fields, cnt, nodesp)) {
                FieldDclNode *field = (FieldDclNode*)*nodesp;
                if (field->vtype && holdsPointer(field->vtype, 0)) {
                    promise = 1;
                    break;
                }
            }
        }
        char text[2048];
        snprintf(text, sizeof(text), "%s %s:%u %s [%s]", promise ? "promise" : "provable",
            spellFile((INode*)str), (unsigned)str->linenbr, name, label);
        addLine(&sites, copyText(text));
    }
}

static void walkStruct(StructNode *str) {
    char *svowner = curOwner;
    char *name = str->namesym ? &str->namesym->namestr : "?";
    if (str->genericinfo != NULL) {
        // The template's own declaration is read for its promises (a field of type *T holds a
        // pointer whatever T is); its methods only through the instances
        reportPromises(str, name);
        reportGeneric((INode*)str, name, walkInstances(str->genericinfo, (INode*)str));
        return;
    }
    reportPromises(str, name);
    curOwner = name;
    walkNodeList(&str->nodelist);
    walkNodeList(&str->fields);
    curOwner = svowner;
}

static void walk(INode *node) {
    if (node == NULL)
        return;
    // Expressions of pointer type, one per source position
    if (isExpNode(node) && node->tag != BlockTag && node->lexer && isPtrExp(node)) {
        char text[1536];
        snprintf(text, sizeof(text), "%s\t%u:%d:%s", spellFile(node), (unsigned)node->linenbr,
            (int)(node->srcp - node->linep), spellFn());
        addLine(&ptrops, copyText(text));
    }

    switch (node->tag) {
    case ProgramTag:
        walkNodes(((ProgramNode*)node)->modules); break;
    case ModuleTag:
        walkNodes(((ModuleNode*)node)->nodes); break;
    case FnDclTag:
        if (((FnDclNode*)node)->genericinfo != NULL) {
            FnDclNode *fn = (FnDclNode*)node;
            uint32_t made = walkInstances(fn->genericinfo, node);
            reportGeneric(node, fn->namesym ? &fn->namesym->namestr : "?", made);
        } else if (!((FnDclNode*)node)->later)     // A body not made is not this program's code (fnbody.h)
            walkFn((FnDclNode*)node);
        break;
    case FnOverloadDclTag:
        walkNodes(((FnOverloadDclNode*)node)->overloads); break;
    case VarDclTag:
        walk(((VarDclNode*)node)->value); break;
    case ConstDclTag:
        walk(((ConstDclNode*)node)->value); break;
    case FieldDclTag:
        walk(((FieldDclNode*)node)->value); break;
    case StructTag:
        walkStruct((StructNode*)node); break;
    case BlockTag:
        walkNodes(((BlockNode*)node)->stmts); break;
    case IfTag:
        walkNodes(((IfNode*)node)->condblk); break;
    case BreakTag: case ContinueTag: case BlockRetTag: case ReturnTag:
        walk(((BreakRetNode*)node)->exp); break;
    case AssignTag:
        walkWritten(((AssignNode*)node)->lval);
        walk(((AssignNode*)node)->rval);
        break;
    case SwapTag:
        walk(((SwapNode*)node)->lval);
        walk(((SwapNode*)node)->rval);
        break;
    case VTupleTag:
        walkNodes(((TupleNode*)node)->elems); break;
    case ArrayLitTag:
        walkNodes(((ArrayNode*)node)->dimens);
        walkNodes(((ArrayNode*)node)->elems);
        break;
    case ArrIndexTag:
        if (node != suppressed && isPtrPlace(node))
            report("deref", node, NULL);
        walk(((FnCallNode*)node)->objfn);
        walkNodes(((FnCallNode*)node)->args);
        break;
    case FnCallTag:
        walkCall((FnCallNode*)node); break;
    case FldAccessTag:
        if (isUnionMember(node))
            report("union-read", node, NULL);
        // fall through
    case TypeLitTag:
        walk(((FnCallNode*)node)->objfn);
        walkNodes(((FnCallNode*)node)->args);
        break;
    case CastTag:
        walkCast((CastNode*)node); break;
    case NameUseTag:
        walkName((NameUseNode*)node); break;
    case IsTag:
        walk(((CastNode*)node)->exp); break;
    case DerefTag:
        if (node != suppressed && isPtrPlace(node))
            report("deref", node, NULL);
        walk(((StarNode*)node)->vtexp);
        break;
    case BorrowTag: case ArrayBorrowTag:
        walkBorrow((RefNode*)node); break;
    case AllocateTag:
        walk(((RefNode*)node)->vtexp); break;
    case NotLogicTag:
        walk(((LogicNode*)node)->lexp); break;
    case OrLogicTag: case AndLogicTag:
        walk(((LogicNode*)node)->lexp);
        walk(((LogicNode*)node)->rexp);
        break;
    case AwaitTag:
        walk(((AwaitNode*)node)->exp); break;
    case YieldTag:
        walk(((YieldNode*)node)->exp); break;
    case DestructTag:
        walk(((DestructNode*)node)->exp); break;
    case NamedValTag:
        walk(((NamedValNode*)node)->val); break;
    case OfEntryTag: case FillEntryTag: case PairEntryTag: case EachEntryTag: case YieldEntryTag:
        walk(((EntryNode*)node)->first);
        walk(((EntryNode*)node)->val);
        break;
    case RefCountTag:
        walk(((RefCountNode*)node)->exp); break;
    case HollowTag:
        walk(((HollowNode*)node)->exp); break;
    case DropFlagTag:
        walk(((DropFlagNode*)node)->release); break;
    case TempTag:
        walk(((TempNode*)node)->exp); break;
    default:
        break;
    }
}

static int cmpLines(const void *a, const void *b) {
    return strcmp(*(char * const *)a, *(char * const *)b);
}

// Sort a set and drop repeats; returns how many lines remain
static size_t sortUnique(LineSet *set) {
    if (set->used == 0)
        return 0;
    qsort(set->lines, set->used, sizeof(char *), cmpLines);
    size_t out = 1;
    for (size_t i = 1; i < set->used; ++i)
        if (strcmp(set->lines[i], set->lines[out - 1]) != 0)
            set->lines[out++] = set->lines[i];
    set->used = out;
    return out;
}

void trustReport(INode *pgm) {
    walk(pgm);
    sortUnique(&sites);
    for (size_t i = 0; i < sites.used; ++i)
        printf("%s\n", sites.lines[i]);
    // The pointer expressions that are not sites, counted by file
    size_t total = sortUnique(&ptrops);
    for (size_t i = 0; i < ptrops.used; ) {
        size_t len = strcspn(ptrops.lines[i], "\t");
        size_t j = i;
        while (j < ptrops.used && strncmp(ptrops.lines[j], ptrops.lines[i], len + 1) == 0)
            ++j;
        printf("pointer-operations %.*s %u\n", (int)len, ptrops.lines[i], (unsigned)(j - i));
        i = j;
    }
    printf("unreported-pointer-operations %u\n", (unsigned)total);
    fflush(stdout);
}
