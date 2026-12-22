/** Name and Member Use nodes.
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"

#include <ctype.h>
#include <string.h>
#include <assert.h>

// Create a new name use node
NameUseNode *newNameUseNode(Name *namesym) {
    NameUseNode *name;
    newNode(name, NameUseNode, NameUseTag);
    // Type checking replaces this with the declaration's type. A use inside a
    // template that is only ever cloned -- a trait's default method, a generic's
    // body -- is never type checked at all, and keeps it.
    name->vtype = unknownType;
    name->dclnode = NULL;
    name->namesym = namesym;
    name->lifeuse = NULL;
    name->yieldeach = 0;
    return name;
}

// The same, positioned on an existing node rather than on wherever the lexer
// happens to be. A name use the parser synthesizes after it has consumed the
// construct it belongs to would otherwise carry the position of whatever the
// lexer had moved on to.
NameUseNode *newNameUseFromLex(Name *namesym, INode *lexnode) {
    NameUseNode *name = newNameUseNode(namesym);
    inodeLexCopy((INode*)name, lexnode);
    return name;
}

// Create a working variable for a value we intend to reuse later
// The vardcl is appended to a list of nodes, and the nameuse node to it is returned
INode *newNameUseAndDcl(Nodes **nodesp, INode *val, uint16_t scope) {
    VarDclNode *var = (VarDclNode*)newVarDclFull(tempName, VarDclTag, unknownType, (INode*)immPerm, val);
    var->scope = scope;
    nodesAdd(nodesp, (INode*)var);
    NameUseNode *varuse = newNameUseNode(tempName);
    varuse->dclnode = (INode*)var;
    return (INode*)varuse;
}

// Create a new nameuse node pointing to an existing dclnode
INode *newNameUseFromDclNode(INode *dclnode, INode *lexnode) {
    Name *name = inodeGetName(dclnode);
    NameUseNode *fnuse = newNameUseNode(name);
    inodeLexCopy((INode*)fnuse, lexnode);
    fnuse->dclnode = dclnode;
    if (!isTypeNode(dclnode))
        fnuse->vtype = ((IExpNode*)dclnode)->vtype;
    return (INode *)fnuse;
}

// Create a member name: a field, method or operator name to be applied to a
// value. It is an ordinary name use that name resolution never sees -- it
// lives in a call's member slot, which fnCallNameRes leaves alone -- and it
// stays bound to nothing until fnCallLowerMethod selects the member against
// the receiver's type.
NameUseNode *newMemberUseNode(Name *namesym) {
    return newNameUseNode(namesym);
}

// Clone NameUse
INode *cloneNameUseNode(CloneState *cstate, NameUseNode *node) {
    // The splice 'val.#f' of a '#each #f in #fields(T)' being expanded: the field's name
    INode *spliced = fieldEachSplice(node);
    if (spliced)
        return spliced;
    NameUseNode *newnode;
    newnode = memAllocBlk(sizeof(NameUseNode));
    memcpy(newnode, node, sizeof(NameUseNode));
    newnode->dclnode = cloneDclFix(node->dclnode);
    // A generic type's own name, bare, inside the instance being made of it
    // ('self: &mut List'): it holds what its arguments hold, each type
    // parameter's borrows named ''+T' (row 1409), as 'List[T]' would
    if (node->lifeuse == NULL && newnode->dclnode != node->dclnode && node->dclnode
        && node->dclnode->tag == StructTag && ((StructNode*)node->dclnode)->genericinfo
        && cstate->parms == ((StructNode*)node->dclnode)->genericinfo->parms && cstate->args)
        lifeUseInstance(newnode, NULL, cstate->args);
    return (INode *)newnode;
}

// The declaration a name use names, at the end of its chain of names,
// or NULL while it is unresolved
INode *nameUseGetDcl(NameUseNode *name) {
    INode *dcl = name->dclnode;
    // An alias stands for what its target names, so a use bound to one answers
    // for that: a folded method's alias is asked and answers as the method
    while (dcl) {
        if (isNameUseNode(dcl))
            dcl = ((NameUseNode*)dcl)->dclnode;
        else if (dcl->tag == AliasDclTag)
            dcl = ((AliasDclNode*)dcl)->target;
        else
            break;
    }
    return dcl;
}

// The group a name use belongs to, asked of the declaration it names: a
// variable, function, overload set, field or constant makes it an expression; a
// macro or a generic parameter makes it a meta node; every other declaration
// makes it a type. That last is a fallthrough rather than a claim: a module is
// not a type, and a use of its name answers as one, which itypeRefuseModule
// refuses where a type is wanted. A name bound to nothing --
// not yet resolved, or a member name before type check selects the member
// against the receiver's type -- is in no group: not an expression, not a
// type, not a meta node.
NodeGroup nameUseGroup(NameUseNode *name) {
    INode *dcl = nameUseGetDcl(name);
    if (dcl == NULL)
        return StmtGroup;
    switch (dcl->tag) {
    case VarDclTag:
    case FnDclTag:
    case FnOverloadDclTag:
    case FieldDclTag:
    case ConstDclTag:
        return ExpGroup;
    case MacroDclTag:
    case GenVarDclTag:
        return MetaGroup;
    default:
        return TypeGroup;
    }
}

// Does this node name a declaration with the given tag? No for a node that is
// not a name use, and for a name use bound to nothing yet
int nameUseNames(INode *node, uint16_t dcltag) {
    if (!isNameUseNode(node))
        return 0;
    INode *dcl = nameUseGetDcl((NameUseNode*)node);
    return dcl != NULL && dcl->tag == dcltag;
}

// Serialize a name use node
void nameUsePrint(NameUseNode *name) {
    inodeFprint("%s", &name->namesym->namestr);
}

// Mark what a use inside an expanded body names (NameResState.expander): an
// importer generates that body in its own object, so a function or global it
// names must be a symbol the importer can link against, private or not. A type
// it names is marked too: the body can call that type's methods through a
// value, which only type check binds. An overload name marks every candidate,
// as selection has not yet chosen one. Only the declaring module's own compile
// reads the mark (dclIsExported). Called for a bare name here, and for a path
// by fnCallNameResPath, which binds it.
//
// Each declaration the use reaches is also recorded against the body
// (exportReachAdd): an alias it names on the way, and a macro or a const,
// which have no symbol to mark. The include-file generator follows those
// records, so that what a body it copies names is declared beside it.
static void nameUseMarkOne(NameResState *pstate, INode *dcl) {
    DclInfo *dclinfo = inodeGetDclInfo(dcl);
    if (dclinfo->owner == NULL)   // a local or a parameter has no symbol
        return;
    // (a generator not known to be expanded only records the reach: exportGenReach)
    if (!exportIsCondStep(pstate->expander))
        dclinfo->facts |= DclExpandReached;
    exportReachAdd(pstate->expander, dcl);
}

void nameUseMarkExpandReached(NameResState *pstate, NameUseNode *name) {
    if (pstate->expander == NULL)
        return;
    // Every declaration on the way to what the name means: an 'alias', then
    // what it stands for. A fold's alias is the fold's, not a declaration
    INode *dcl = name->dclnode;
    while (dcl) {
        if (isNameUseNode(dcl)) {
            dcl = ((NameUseNode*)dcl)->dclnode;
            continue;
        }
        if (dcl->tag != AliasDclTag)
            break;
        if (dcl->flags & FlagTypeAlias)
            exportReachAdd(pstate->expander, dcl);
        dcl = ((AliasDclNode*)dcl)->target;
    }
    if (dcl == NULL)
        return;
    switch (dcl->tag) {
    case FnOverloadDclTag: {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(((FnOverloadDclNode*)dcl)->overloads, cnt, nodesp))
            nameUseMarkOne(pstate, *nodesp);
        break;
    }
    case FnDclTag:
    case VarDclTag:
    case StructTag:
        nameUseMarkOne(pstate, dcl);
        break;
    case MacroDclTag:
        // A use may expand any macro of the name's set, so an importer needs them all
        for (MacroDclNode *m = (MacroDclNode*)dcl; m; m = m->more)
            exportReachAdd(pstate->expander, (INode*)m);
        break;
    case ConstDclTag:
        exportReachAdd(pstate->expander, dcl);
        break;
    default:
        break;
    }
}

// A generator method's body runs in the struct that is the generator, whose
// fields are its parameters and the receiver (GenInfo.recv), so the type's own
// fields are not the scope's to hook. A bare name there means what it means in any
// method -- 'self.field' -- unless a local or a parameter of the generator is
// named so, which shadows it as it shadows a field. The use is rewritten to a
// member access on the receiver, 'self.field' read as the author's 'self'; type
// check finds the field by its name in the receiver's type, an instance's too.
// A bare method name is refused, since only a field is reached this way.
// Returns whether the use was rewritten or refused.
static int nameUseGenMember(NameResState *pstate, NameUseNode **namep) {
    NameUseNode *name = *namep;
    if (pstate->typenode->tag != StructTag)
        return 0;
    GenInfo *info = yieldGenOfStruct(pstate->typenode);
    if (info == NULL || info->recv == NULL || info->recvtype == NULL || name->namesym == info->recv)
        return 0;
    // A member of the generator's struct is the scope's own (a parameter was bound
    // by nameUseGenParm, before this); a local has no owner
    if (namespaceFind(&((StructNode*)pstate->typenode)->namespace, name->namesym))
        return 0;
    INode *dcl = name->dclnode;
    if (dcl && dcl->tag == VarDclTag && inodeGetDclInfo(dcl)->owner == NULL)
        return 0;
    INode *member = namespaceFind(&info->recvtype->namespace, name->namesym);
    if (member == NULL)
        return 0;
    if (member->tag == FnDclTag || member->tag == FnOverloadDclTag) {
        errorMsgNode((INode*)name, ErrorBareMbr,
            "In a generator method, %s is a method of the type and must be reached through self, as self.%s",
            &name->namesym->namestr, &name->namesym->namestr);
        return 1;
    }
    if (member->tag != FieldDclTag || !(member->flags & FlagMethFld))
        return 0;
    NameUseNode *recvuse = newNameUseNode(info->recv);
    copyNodeLex(recvuse, name);
    FnCallNode *access = newFnCallNode((INode*)recvuse, 0);
    access->methfld = (INode*)newMemberUseNode(name->namesym);
    copyNodeLex(access->methfld, name);
    copyNodeLex(access, name);
    *((FnCallNode**)namep) = access;
    inodeNameRes(pstate, (INode**)namep);
    return 1;
}

// A generator's parameters are fields of its struct under names no source can
// spell (GenInfo.parmhidden), so a bare name in the body that the author gave a
// parameter is not hooked to anything the struct has. It names the parameter's
// field unless a local of the body (or the step's own receiver) is named so,
// which shadows it as it shadows any field. Returns whether the use was bound.
static int nameUseGenParm(NameResState *pstate, NameUseNode *name) {
    if (pstate->typenode->tag != StructTag)
        return 0;
    GenInfo *info = yieldGenOfStruct(pstate->typenode);
    if (info == NULL)
        return 0;
    Name *hidden = yieldGenParmHidden(info, name->namesym);
    if (hidden == NULL)
        return 0;
    INode *dcl = name->dclnode;
    if (dcl && dcl->tag == VarDclTag && inodeGetDclInfo(dcl)->owner == NULL)
        return 0;
    INode *field = namespaceFind(&((StructNode*)pstate->typenode)->namespace, hidden);
    if (field == NULL || field->tag != FieldDclTag)
        return 0;
    // The use is re-read as a member of 'self' by the field's name (type check),
    // so it takes the hidden one, which reads as the author's in a diagnostic
    name->dclnode = field;
    name->namesym = hidden;
    return 1;
}

// By declaration, not by DclLifecycle: that mark is made when the module is type
// checked, which may be after a use of it elsewhere is resolved, and an include
// file's declaration never gets it. A module-level function under either name
// is the module's lifecycle function, or malformed and reported as such.
int nameUseLifecycleNamed(NameUseNode *name) {
    INode *dcl = name->dclnode;
    if (dcl == NULL || dcl->tag != FnDclTag || (dcl->flags & FlagMethFld))
        return 0;
    Name *fnname = ((FnDclNode*)dcl)->namesym;
    if (fnname != initName && fnname != finalName)
        return 0;
    INode *owner = inodeGetOwner(dcl);
    if (owner == NULL || owner->tag != ModuleTag)
        return 0;
    errorMsgNode((INode*)name, ErrorLifecycleNamed,
        "%s is a module's lifecycle function: a module's init and final are run by the runtime, once, and may not be called, borrowed or named.",
        &fnname->namestr);
    return 1;
}

// A bare name inside an enum's braces that bound to one of its variants while
// the module declares something else of the same name: the rules mean the
// variant, and the errors of an author who meant the other do not say so. Each
// such use is kept for nameUseShadowNotes.
typedef struct VariantShadow {
    struct VariantShadow *next;
    NameUseNode *use;
    StructNode *variant;
    INode *outer;       // What the module declares under the name
} VariantShadow;
static VariantShadow *variantShadows = NULL;
static VariantShadow **variantShadowsEnd = &variantShadows;

static void nameUseShadowRecord(NameResState *pstate, NameUseNode *name) {
    INode *dcl = name->dclnode;
    if (pstate->mod == NULL || dcl->tag != StructTag || !(dcl->flags & HasTagField)
        || (dcl->flags & (EnumType | TraitType)))
        return;
    INode *owner = inodeGetOwner(dcl);
    if (owner == NULL || owner->tag != StructTag || !(owner->flags & EnumType))
        return;
    INode *outer = namespaceFind(&pstate->mod->namespace, name->namesym);
    if (outer == NULL || outer == dcl)
        return;
    VariantShadow *shadow = (VariantShadow*)memAllocBlk(sizeof(VariantShadow));
    shadow->next = NULL;
    shadow->use = name;
    shadow->variant = (StructNode*)dcl;
    shadow->outer = outer;
    *variantShadowsEnd = shadow;
    variantShadowsEnd = &shadow->next;
}

static int nameUseWordChar(char c) {
    return c == '_' || (c & 0x80) || isalnum((unsigned char)c);
}

// Does the source line write the variant by its path, 'Shape.Circle' or
// 'Shape[T].Circle'?
static int nameUseLinePaths(char *line, char *enumname, char *variant) {
    size_t elen = strlen(enumname);
    size_t vlen = strlen(variant);
    for (char *p = line; *p && *p != '\n'; ++p) {
        if (strncmp(p, enumname, elen) != 0 || (p > line && nameUseWordChar(p[-1])))
            continue;
        char *q = p + elen;
        if (*q == '[') {
            int depth = 0;
            do {
                depth += *q == '[' ? 1 : *q == ']' ? -1 : 0;
                ++q;
            } while (depth > 0 && *q && *q != '\n');
        }
        if (*q == '.' && strncmp(q + 1, variant, vlen) == 0 && !nameUseWordChar(q[1 + vlen]))
            return 1;
    }
    return 0;
}

// Does the note at this use explain an error? Yes when one was reported on the
// use's own line, or on a line that writes the variant by its path, where values
// meet the type the use gave it
static int nameUseShadowExplains(VariantShadow *shadow) {
    char *enumname = &((StructNode*)inodeGetOwner((INode*)shadow->variant))->namesym->namestr;
    char *line;
    for (size_t n = 0; (line = errorLine(n)) != NULL; ++n)
        if (line == shadow->use->linep
            || nameUseLinePaths(line, enumname, &shadow->use->namesym->namestr))
            return 1;
    return 0;
}

// One note for each variant, at its first use that explains an error
void nameUseShadowNotes(void) {
    if (errorsOwn() == 0)
        return;
    // The notes are not errors, so printing one adds nothing to explain
    for (VariantShadow *shadow = variantShadows; shadow; shadow = shadow->next) {
        INode *outer = shadow->outer;
        if (outer->tag == AliasDclTag)
            outer = aliasDclResolve(outer);
        if (outer == NULL || outer->tag != StructTag || outer == (INode*)shadow->variant
            || !nameUseShadowExplains(shadow))
            continue;
        // Drop the variant's later uses: one note says it
        for (VariantShadow *later = shadow; later->next;) {
            if (later->next->variant == shadow->variant)
                later->next = later->next->next;
            else
                later = later->next;
        }
        char *name = &shadow->use->namesym->namestr;
        errorMsgNode((INode*)shadow->use, Uncounted,
            "... %s here is the variant of %s, not the %s %s: inside an enum's braces, its variants' names come first.",
            name, &((StructNode*)inodeGetOwner((INode*)shadow->variant))->namesym->namestr,
            (outer->flags & EnumType) ? "enum" : (outer->flags & TraitType) ? "trait" : "struct", name);
    }
}

// A use takes lifetimes where it names a type, not a value, type parameter,
// function, global, const or module: there they are refused and dropped
void nameUseLifeCheck(NameUseNode *use) {
    if (use->lifeuse == NULL || use->dclnode == NULL)
        return;
    uint16_t tag = use->dclnode->tag;
    if (tag == FnDclTag || tag == FnOverloadDclTag || tag == VarDclTag || tag == FieldDclTag
        || tag == ConstDclTag || tag == ModuleTag || tag == GenVarDclTag) {
        errorMsgNode(use->lifeuse->at, ErrorLifetimeArgs, "Lifetimes are named on a struct's use by its name: 'Cursor['a]'.");
        use->lifeuse = NULL;
    }
}

FnDclNode *nameUseFn = NULL;

// Did the function around an '&fn' literal declare this name before the literal?
static int nameUseEnclosingDeclares(FnDclNode *fn, Name *sym) {
    for (uint32_t i = 0; i < fn->encnamecnt; ++i)
        if (fn->encnames[i] == sym)
            return 1;
    return 0;
}

// Handle name resolution for name use references: point dclnode at the name's
// declaration. That is all a use needs -- whether it is a type, a value or a
// macro is asked of the declaration (nameUseGroup), and a bare field name is
// lowered to 'self.field' by type check, which has the type that lowering needs.
//
// Every name that reaches here is a bare one. A name reached through a
// namespace was written as a member access and is bound by fnCallNameRes, which
// collapses the path; the node it leaves behind arrives here already resolved.
void nameUseNameRes(NameResState *pstate, NameUseNode **namep) {
    NameUseNode *name = *namep;

    // If name is already "resolved", we are done. This happens for de-sugaring
    // logic that creates pre-resolved phantom variables, and for a name the
    // path collapse bound.
    if (name->dclnode)
        return;

    // A bare name is already hooked into the global name table by whichever
    // scope owns it, innermost last, so this is one pointer read and no walk
    name->dclnode = name->namesym->node;
    nameUseLifeCheck(name);

    // In a generator's body a bare name may be a parameter, which is a field of
    // the generator's struct; in a generator method's, a field of the receiver
    int genparm = yieldAny() && pstate->typenode && nameUseGenParm(pstate, name);
    if (!genparm && yieldAny() && pstate->typenode && nameUseGenMember(pstate, namep))
        return;

    if (!name->dclnode) {
        // A pattern's bare root may be a variant of the matched value's enum,
        // which only type check knows: castPatternBind binds it or reports it
        if (name->flags & FlagPattern)
            return;
        // An import with 'as' binds its module under the new name only
        ImportNode *renaming = pstate->mod ? importRenaming(pstate->mod, name->namesym) : NULL;
        // An interpolated string met as a value is a String, which collections declares
        if (name->flags & FlagInterpString)
            errorMsgNode((INode*)name, ErrorUnkName,
                "An interpolated string $\"...\" met anywhere but a send is a String, and no String is in scope here: import it with 'import collections use String;'. Sent directly ('out <- $\"...\"') it needs no String.");
        // A closure naming the variable it is the value of: it cannot call itself
        else if (pstate->closure && name->namesym == pstate->declaring)
            errorMsgNode((INode*)name, ErrorClosureSelf,
                "A closure cannot call itself: %s is not yet a name inside the closure that is its value. For recursion, write a named function.",
                &name->namesym->namestr);
        else if (renaming)
            errorMsgNode((INode*)name, ErrorUnkName,
                "The name %s does not refer to a declared name: this module imports %s as %s, which is the name it is reached by here.",
                &name->namesym->namestr, &name->namesym->namestr, &renaming->rename->namestr);
        // The single-owner region was called 'So' once; no alias is kept, so the old
        // name is an unknown one, and says what it became
        else if (strcmp(&name->namesym->namestr, "So") == 0)
            errorMsgNode((INode*)name, ErrorUnkName,
                "The name So does not refer to a declared name: So is now Uni, the single-owner region.");
        else if (nameUseFn && nameUseEnclosingDeclares(nameUseFn, name->namesym))
            errorMsgNode((INode*)name, ErrorUnkName,
                "The name %s does not refer to a declared name: an '&fn' literal is a function reference and sees no locals; write 'fn () {...}' to borrow them",
                &name->namesym->namestr);
        else
            errorMsgNode((INode*)name, ErrorUnkName,
                "The name %s does not refer to a declared name", &name->namesym->namestr);
        return;
    }

    // In a method, a bare member name means 'self.member', and type check reaches
    // it through the method's own receiver. A macro method's body is expanded into
    // whichever function uses it, whose self -- if it has one -- is not this
    // type's, so the body has to write 'self.member' itself. Refused here, where
    // the name is known to be a member, rather than left to expand into a
    // reference to the wrong receiver.
    if (pstate->macromethod && inodeIsMember(name->dclnode))
        errorMsgNode((INode*)name, ErrorBareMbr,
            "In a macro method, %s must be reached through self, as self.%s",
            &name->namesym->namestr, &name->namesym->namestr);

    nameUseMarkExpandReached(pstate, name);
    nameUseShadowRecord(pstate, name);

    // The declaration stays attached after the diagnostic, as a private path's does
    nameUseLifecycleNamed(name);

    // Inside a closure literal, a variable of the code around is one it borrows
    closureNoteUse(pstate, name);
}

// Report a use of a member of a generic type itself, such as 'Box.stat' on a
// 'struct Box[T]', and return 1 if it is one. The generic has no members of its
// own to reach: every instance has its copy, the only one given a symbol, so the
// use must say which instance. A use inside the generic's body reaches here
// already re-pointed at its instance's member by the clone (cloneStructNode).
int nameUseTemplateMember(NameUseNode *name, INode *dcl) {
    INode *owner = inodeGetOwner(dcl);
    if (owner == NULL || owner->tag != StructTag || ((StructNode*)owner)->genericinfo == NULL)
        return 0;
    // A member the instance was cloned without, its 'where' clause unmet, is
    // left naming the generic's own by a body that names it bare
    if (dcl->tag == FnDclTag && genericReportTemplateMember((INode*)name, (FnDclNode*)dcl))
        return 1;
    Name *ownername = ((StructNode*)owner)->namesym;
    // A function is reached through an instance (fnCallTypeInstancePath); any
    // other member is not yet
    if (dcl->tag == FnDclTag || dcl->tag == FnOverloadDclTag)
        errorMsgNode((INode*)name, ErrorArgCount,
            "%s is generic, so %s belongs to each of its instances: name one with type arguments, as %s[...].%s.",
            &ownername->namestr, &name->namesym->namestr, &ownername->namestr, &name->namesym->namestr);
    else
        errorMsgNode((INode*)name, ErrorArgCount,
            "%s is generic, so %s belongs to each of its instances, named with type arguments as %s[...]; reaching it through an instance is not built.",
            &ownername->namestr, &name->namesym->namestr, &ownername->namestr);
    return 1;
}

// Report a bare field or method name where there is no self to reach it through.
//
// A member's name shadows the module's names inside its type, signatures
// included, as any inner name shadows an outer one. So where the member is named
// like a module this module binds -- 'fn mesh(self: &) mesh.Mesh' -- the author
// meant the module, and the diagnostic names the two ways to reach it: bind the
// import under another name, or walk to it from this module's own name, which
// no member hides. The first is offered only where an import is what binds the
// module here; a submodule, or a module a fold brought in, is renamed elsewhere.
void nameUseNoSelf(TypeCheckState *pstate, NameUseNode *name) {
    INode *member = name->dclnode;
    char *kind = member->tag == FieldDclTag ? "field" : "method";
    // A method knows its type; a field does not, and is met inside the type
    INode *type = inodeGetOwner(member);
    if (type == NULL)
        type = pstate->typenode;
    ModuleNode *mod = type ? dclInfoGetModule(type) : NULL;
    INode *binding = mod ? namespaceFind(&mod->namespace, name->namesym) : NULL;
    INode *bound = aliasDclResolve(binding);
    if (bound == NULL || bound->tag != ModuleTag || bound == (INode*)mod || type->tag != StructTag) {
        errorMsgNode((INode*)name, ErrorUnkName,
            "%s is a %s, and there is no self here to reach it through.",
            &name->namesym->namestr, kind);
        return;
    }
    char *namestr = &name->namesym->namestr;
    char *typestr = &((StructNode*)type)->namesym->namestr;
    char *modstr = &mod->namesym->namestr;
    if (binding->tag == AliasDclTag && (binding->flags & FlagImportName))
        errorMsgNode((INode*)name, ErrorUnkName,
            "%s is a %s, and there is no self here to reach it through. Inside %s its name hides the module this module imports as %s. Import the module under another name, as in 'import %s as %smod;', or reach it through this module's own name, as in '%s.%s'.",
            namestr, kind, typestr, namestr, &((ModuleNode*)bound)->namesym->namestr, namestr, modstr, namestr);
    else
        errorMsgNode((INode*)name, ErrorUnkName,
            "%s is a %s, and there is no self here to reach it through. Inside %s its name hides the module %s. Reach the module through this module's own name, as in '%s.%s'.",
            namestr, kind, typestr, namestr, modstr, namestr);
}

// A generic base's name, bare inside an extension's braces, was bound by name
// resolution to the base's template, whose members only its instances have. What
// it names in the function being checked is the member of the base instance this
// extension stands on, so the use is pointed there (structEnumBaseInstanceMember).
// A qualified name is left alone: 'Base.name' asks for the template's own member.
void nameUseBaseInstanceMember(TypeCheckState *pstate, NameUseNode *name) {
    if (name->flags & FlagQualified)
        return;
    INode *where = pstate->fn ? inodeGetOwner((INode*)pstate->fn) : NULL;
    if (where == NULL || where->tag != StructTag)
        where = pstate->typenode;
    INode *member = structEnumBaseInstanceMember(where, name->dclnode);
    if (member)
        name->dclnode = member;
}

// What a term is before it is checked, for nameUseNoValue: 1 a name, 2 a call giving type
// arguments in parentheses ('h(S)'), which type check rewrites to the name of an instance, else 0
int nameUseWasName(INode *node) {
    if (isNameUseNode(node))
        return 1;
    return node->tag == FnCallTag && fnCallHasTypeArgs((FnCallNode*)node) ? 2 : 0;
}

int nameUseNoValue(INode *node, int wasName) {
    if (node == NULL)
        return 0;
    if (!wasName) {
        // A type written otherwise than as a bare name, '*Point;', '&Point;', 'Box[i32];',
        // has no value either, and code generation has none to make
        if (!isTypeNode(node) && !(isNameUseNode(node) && nameUseGroup((NameUseNode*)node) == TypeGroup))
            return 0;
        iexpNotTypedMsg(node);
        return 1;
    }
    if (isNameUseNode(node)) {
        NameUseNode *name = (NameUseNode*)node;
        INode *dcl = nameUseGetDcl(name);
        if (dcl == NULL || ((IExpNode*)name)->vtype == errorType)
            return 0;
        if (dcl->tag == FnDclTag && wasName == 2) {
            // Not 'h names a function': the statement was an instantiation, and its brackets are
            // what give a generic its type arguments
            errorMsgNode(node, ErrorNoSize,
                "%s(...) gives the generic function %s its type arguments, which makes the function and does not call it: type arguments are written in brackets, '%s[...]', and the call follows, '%s[...]()'.",
                &name->namesym->namestr, &name->namesym->namestr, &name->namesym->namestr, &name->namesym->namestr);
            ((IExpNode*)name)->vtype = errorType;
            return 1;
        }
        // 'g[i64];' on a generic module makes the instance, which is the statement's purpose
        if (wasName == 2 && (nameUseGroup(name) != TypeGroup || dcl->tag == ModuleTag))
            return 0;
        if (dcl->tag == FnDclTag) {
            errorMsgNode(node, ErrorNoSize,
                "%s names a function, and a function signature is not a value at all: call it with '%s()', or use a reference to it.",
                &name->namesym->namestr, &name->namesym->namestr);
            ((IExpNode*)name)->vtype = errorType;
            return 1;
        }
        if (nameUseGroup(name) != TypeGroup)
            return 0;
    }
    else if (!isTypeNode(node))
        return 0;
    iexpNotTypedMsg(node);
    return 1;
}

// Handle type check for variable/function name use references
void nameUseTypeCheck(TypeCheckState *pstate, NameUseNode **namep) {
    NameUseNode *name = *namep;
    // A use bound to an alias is a use of what the alias stands for, from here
    // on: everything below reads the declaration's type and tag
    AliasDclNode *alias = name->dclnode->tag == AliasDclTag ? (AliasDclNode*)name->dclnode : NULL;
    if (alias) {
        AliasDclNode *genalias = aliasDclGeneric((INode*)alias);
        if (genalias) {
            uint32_t expected = genalias->genericinfo->parms->used;
            errorMsgNode((INode*)name, ErrorArgCount, "The alias %s takes %u type argument%s, and this gives 0.",
                &genalias->namesym->namestr, expected, expected == 1 ? "" : "s");
            name->vtype = errorType;
            return;
        }
        INode *dcl = aliasDclResolve(name->dclnode);
        if (dcl == NULL) {
            // The fold that made the alias failed to bind it, and said so
            name->vtype = errorType;
            return;
        }
        name->dclnode = dcl;
    }

    // A name a global's 'use' clause folded into this module is reached through
    // that global, so the use is lowered to 'global.name' -- the path the author
    // could have written, which is why nothing after this is new. Both a field
    // and a method arrive here; a method being CALLED is lowered by
    // fnCallTypeCheck instead, before it reads the callee, so what is left here
    // is a member read. Qualification makes no difference: 'mymod.speed' names
    // the module's binding, and the binding is still reached through the global.
    if (alias && alias->through) {
        *((FnCallNode**)namep) = aliasDclThroughAccess(alias, (INode*)name);
        inodeTypeCheckAny(pstate, (INode**)namep);
        return;
    }
    // Inside a closure's '()', a variable of the code around that the closure
    // holds, or one of its state entries, is its field
    if (closureUse(pstate, namep))
        return;
    nameUseBaseInstanceMember(pstate, name);
    if (nameUseTemplateMember(name, name->dclnode)) {
        name->vtype = errorType;
        return;
    }
    // An overload name has no value of its own: it names a set of concrete
    // declarations. Only a call may use it, and the call type check selects and
    // rewrites this use to the concrete declaration before reaching here.
    if (name->dclnode->tag == FnOverloadDclTag) {
        errorMsgNode((INode*)name, ErrorOverloadUse,
            "The overload name %s may only be used as the name being called. Use a concrete name for its value.",
            &name->namesym->namestr);
        name->vtype = unknownType;
        return;
    }
    // A bare field name inside a method means 'self.field'. This is lowering --
    // it builds a call node and takes its type from what that call resolves to
    // -- so it belongs to type check. Name resolution did it, with no type to
    // work from. Its counterpart in fnCallTypeCheck covers the disjoint case, a
    // bare *method* name being called.
    //
    // 'bare' is the whole of the condition: a field named through its type,
    // 'Gadget.w', asked for that type's field and not for this method's self.
    if (name->dclnode->tag == FieldDclTag && (name->dclnode->flags & FlagMethFld)
        && !(name->flags & FlagQualified)) {
        // Only a method has a receiver to reach a field through. A field's own
        // default value is analyzed with no function around it, so a name that
        // resolved to a sibling field there has nothing to qualify it.
        // A closure's '()' is a method of its hidden struct, but the member is
        // reached through the self of the method the closure is written in
        if (pstate->fn == NULL || !(pstate->fn->flags & FlagMethFld)
            || (pstate->fn->closure && pstate->fn->closure->outerself == NULL)) {
            nameUseNoSelf(pstate, name);
            name->vtype = errorType;
            return;
        }
        // Build a resolved 'self' node and re-read the name as a member of it
        NameUseNode *selfnode = newNameUseNode(selfName);
        copyNodeLex(selfnode, name);
        selfnode->dclnode = closureSelfParm(pstate->fn);
        selfnode->vtype = ((VarDclNode*)selfnode->dclnode)->vtype;
        FnCallNode *fncall = newFnCallNode((INode *)selfnode, 0);
        fncall->methfld = (INode*)name;
        copyNodeLex(fncall, name); // Copy lexer info into injected node in case it has errors
        fncall->instnode = name->instnode;  // and what instantiated it, which a '&uni' field's error names
        *((FnCallNode**)namep) = fncall;
        inodeTypeCheckAny(pstate, (INode**)namep);
        return;
    }

    // A field named through its type, 'Gadget.w', is asked for with no value of the type to
    // read it from: a field is the per-instance route and has no storage of its own
    // (names-and-namespaces: "a static folds on a type, never through a field"). Generation
    // has nothing to load, so it is refused here, naming the form that works
    if (name->dclnode->tag == FieldDclTag && (name->dclnode->flags & FlagMethFld)
        && (name->flags & FlagQualified)) {
        errorMsgNode((INode*)name, ErrorFieldViaType,
            "%s is a field, which belongs to a value of its type: read it from one, 'value.%s'. Named through the type it has no value.",
            &name->namesym->namestr, &name->namesym->namestr);
        name->vtype = errorType;
        return;
    }

    // Rule 1: reaching a name analyzes the declaration it names, so what is read
    // below is a finished type rather than whatever source order happened to
    // leave behind. A declaration already type checked returns at once; one still
    // under type check returns having established its own type, which is all a use
    // needs and is what lets two functions call each other.
    //
    // Rule 8: a member of a type not yet begun is analyzed under that type's walk
    // state, not this use's, as fnCallDemandCandidates does for a member name.
    // fnDclTypeCheck compares a method's 'self' with the type it is checked under,
    // and passes over a method of a trait or an enum, which its implementers
    // check. A bare name in a generic enum's variant is bound to the enum
    // instance's own method, so a variant's members checked before the enum's
    // found that method unchecked and checked it as the variant's.
    INode *owner = name->dclnode->tag == ConstDclTag ? ((ConstDclNode*)name->dclnode)->owner : inodeGetOwner(name->dclnode);
    if (owner != NULL && owner->tag == StructTag && owner != pstate->typenode
        && !(name->dclnode->flags & (TypeChecked | TypeChecking))) {
        TypeCheckState tstate;
        tstate.typenode = owner;
        tstate.fn = NULL;
        tstate.scope = 0;
        tstate.extend = NULL;
        inodeTypeCheckAny(&tstate, &name->dclnode);
    }
    else
        inodeTypeCheckAny(pstate, &name->dclnode);

    // Rule 6: a constant, and a variable or field whose type is inferred, take
    // their type *from* the value that may name them back, so re-entering one
    // before that type exists leaves nothing to answer with. Every other
    // declaration has established its type by now, so an unknown type here is
    // exactly a definition depending on itself.
    INode *dcl = name->dclnode;
    if (((IExpNode*)dcl)->vtype == unknownType
        && (dcl->flags & TypeChecking) && !(dcl->flags & TypeChecked)) {
        errorMsgNode((INode*)name, ErrorCircular,
            "%s is defined in terms of itself, so it has no type to give.",
            &name->namesym->namestr);
        name->vtype = errorType;
        return;
    }

    name->vtype = ((IExpNode*)dcl)->vtype;
    if (dcl->tag == VarDclTag && ((VarDclNode*)dcl)->nuses < 255)
        ((VarDclNode*)dcl)->nuses++;
}

// Handle type check for type name use references
void nameUseTypeCheckType(TypeCheckState *pstate, NameUseNode **namep) {
    // Do type check on the type declaration this refers to,
    // to ensure it is correct and knows about its infectious constraints
    // Guards are in place to ensure this only will be done once, as early as possible.
    //
    // Naming a type that is still being laid out is not itself an error: the
    // name resolves to the same declaration either way. What such a type cannot
    // answer is its size, and that is asked by whatever wants to hold a value of
    // it -- a field, a variable, an array element -- not here.
    NameUseNode *name = *namep;
    // 'Array' is a type only with its element type and sizes, which name
    // resolution lowers (arrayTypeLower); alone it names nothing
    if (name->dclnode == (INode*)arrayTypeDcl && arrayTypeDcl->genericinfo == NULL) {
        errorMsgNode((INode*)name, ErrorArrayTypeArgs,
            "Array is the array type only with its element type and size: 'Array[T, n]', or 'Array[T, n, m]' with one size for each dimension.");
        *((INode**)namep) = newErrorNode((INode*)name);
        return;
    }
    // 'Vector' likewise: a type only with its lane type and number of lanes
    if (name->dclnode == (INode*)vectorTypeDcl) {
        errorMsgNode((INode*)name, ErrorVectorArgs,
            "Vector is the SIMD vector type only with its lane type and number of lanes: 'Vector[T, N]', as 'Vector[f32, 4]'.");
        *((INode**)namep) = newErrorNode((INode*)name);
        return;
    }
    inodeTypeCheckAny(pstate, &name->dclnode);
    // A type a fold brought in -- a variant a module's 'use' of its enum folded,
    // or a type an import folded -- is named through an alias, which has nothing
    // of its own to check. The type it stands for is what has to be analyzed, as
    // it is when the type is named directly. An 'alias' statement checks its own
    // target, which is a type expression and reaches here by itself.
    // A generic alias it folded in is a template, checked where a use gives its
    // arguments (genericAliasExpand), so there is nothing here to check
    if (name->dclnode->tag == AliasDclTag && !(name->dclnode->flags & FlagTypeAlias)) {
        INode *dcl = aliasDclGeneric(name->dclnode) ? NULL : aliasDclResolve(name->dclnode);
        if (dcl)
            inodeTypeCheckAny(pstate, &dcl);
    }
    // An 'alias' statement checked first as a reference's target, while a
    // layout was in flight, left what it stands for waiting (structTargetWait):
    // a use outside one settles it, as naming the type itself would
    else if (name->dclnode->tag == AliasDclTag)
        structTypeSettle(pstate, (INode*)name);
    // The lifetimes a use names are the struct's to declare
    if (name->lifeuse)
        lifeUseCheck(name);
}

// Ensure variable has a usable value
void nameuseFlow(FlowState *fstate, NameUseNode **nodep) {
    NameUseNode *node = *nodep;
    VarDclNode *vardclnode = (VarDclNode *)((NameUseNode*)node)->dclnode;
    if (vardclnode->tag != VarDclTag)
        return;
    if (fstate->inflightcnt)
        flowGateUse(fstate, vardclnode);
    // An init's 'self: &new' is reached only through itself, once filled
    if (flowNewSelf((INode*)node)) {
        if (!flowThroughSelf)
            errorMsgNode((INode*)node, ErrorInitSelf,
                "In an init, self is reached only through itself: '*self', a field of it, or a method called on it. Passed, stored or returned, it would outlive the init.");
        else if (vardclnode->flowtempflags & VarUnfilled)
            errorMsgNode((INode*)node, ErrorInitSelf,
                "self holds no value until '*self = value' fills it, on every path before this use.");
        return;
    }
    if (!(vardclnode->flowtempflags & VarInitialized))
        errorMsgNode((INode*)node, ErrorMove, "This variable has not been initialized. There is no value to use.");
    else if (vardclnode->flowtempflags & (VarMoved | VarHollow)) {
        // A match on a place reads it in each of its tests: many uses of one
        // variable at one position in the source, said once
        static char *lastMovedAt = NULL;
        static VarDclNode *lastMovedVar = NULL;
        if (lastMovedAt == node->srcp && lastMovedVar == vardclnode)
            return;
        lastMovedAt = node->srcp;
        lastMovedVar = vardclnode;
        if (eachMovedVar((INode*)vardclnode))
            errorMsgNode((INode*)node, ErrorMove,
                "This variable's value was moved into an 'each' over it: its items move, so the loop takes them out and the variable is gone. To walk it and keep it, write 'each x in &%s'.",
                &vardclnode->namesym->namestr);
        else
            errorMsgNode((INode*)node, ErrorMove, "This variable's value has been moved out. It is no longer there to use.");
    }
}

// Ensure the variable at the root of a borrowed place holds a value and was not
// moved out or hollowed: a borrow of a variable never given one would let a
// method read memory that was never written. (A variable given a value on only
// some paths is the path walk's, dropUse.)
void nameuseFlowBorrowed(FlowState *fstate, NameUseNode **nodep) {
    NameUseNode *node = *nodep;
    VarDclNode *vardclnode = (VarDclNode *)((NameUseNode*)node)->dclnode;
    if (vardclnode->tag != VarDclTag)
        return;
    if (fstate->inflightcnt)
        flowGateUse(fstate, vardclnode);
    // A place reached through an init's 'self' holds nothing until it is filled
    if ((vardclnode->flowtempflags & VarUnfilled) && flowNewSelf((INode*)node))
        errorMsgNode((INode*)node, ErrorInitSelf,
            "self holds no value until '*self = value' fills it, on every path before this borrow.");
    if (!(vardclnode->flowtempflags & VarInitialized) && !flowNewSelf((INode*)node))
        errorMsgNode((INode*)node, ErrorMove, "This variable has not been initialized. There is no value to borrow.");
    else if (vardclnode->flowtempflags & (VarMoved | VarHollow)) {
        if (eachMovedVar((INode*)vardclnode))
            errorMsgNode((INode*)node, ErrorMove,
                "This variable's value was moved into an 'each' over it: its items move, so the loop takes them out and the variable is gone. To walk it and keep it, write 'each x in &%s'.",
                &vardclnode->namesym->namestr);
        else
            errorMsgNode((INode*)node, ErrorMove, "This variable's value has been moved out. It is no longer there to use.");
    }
}