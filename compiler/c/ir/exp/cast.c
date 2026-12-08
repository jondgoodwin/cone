/** Handling for cast nodes
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"

#include <stdio.h>

// Create node for recasting to a new type without conversion
CastNode *newRecastNode(INode *exp, INode *type) {
    CastNode *node;
    newNode(node, CastNode, CastTag);
    node->typ = node->vtype = type;
    node->exp = exp;
    node->variants = NULL;
    return node;
}

// Create node for converting exp to a new type
CastNode *newConvCastNode(INode *exp, INode *type) {
    CastNode *node;
    newNode(node, CastNode, CastTag);
    node->flags |= FlagConvert;
    node->typ = node->vtype = type;
    node->exp = exp;
    node->variants = NULL;
    return node;
}

// Clone cast
INode *cloneCastNode(CloneState *cstate, CastNode *node) {
    CastNode *newnode;
    newnode = memAllocBlk(sizeof(CastNode));
    memcpy(newnode, node, sizeof(CastNode));
    newnode->variants = NULL;   // a trait pattern is asked again of the clone's own enum
    newnode->flags &= 0xFFFF - FlagMatchChecked;
    newnode->exp = cloneNode(cstate, node->exp);
    newnode->typ = cloneNode(cstate, node->typ);
    return (INode *)newnode;
}

// Create a new cast node
CastNode *newIsNode(INode *exp, INode *type) {
    CastNode *node;
    newNode(node, CastNode, IsTag);
    node->vtype = (INode*)boolType;  // 'is' answers a question, whatever it asks about
    node->typ = type;
    node->exp = exp;
    node->variants = NULL;
    return node;
}

// The name at the root of a pattern's type. A reference pattern narrows a
// reference, and the name is its referent's. A generic variant written with its
// type arguments is a call until type check instantiates it, and the name is the
// callee. A path, 'Shape.Circle', is a member access until name resolution
// collapses it into a qualified name, and is taken as written: it has no root.
NameUseNode *castPatternName(INode *typ, int *hasargs) {
    if (hasargs)
        *hasargs = 0;
    while (typ != NULL) {
        if (typ->tag == RefTag || typ->tag == VirtRefTag)
            typ = ((RefNode*)typ)->vtexp;
        else if (typ->tag == FnCallTag && (typ->flags & FlagIndex) && ((FnCallNode*)typ)->methfld == NULL) {
            if (hasargs)
                *hasargs = 1;
            typ = ((FnCallNode*)typ)->objfn;
        }
        else
            break;
    }
    if (typ == NULL || !isNameUseNode(typ) || (typ->flags & FlagQualified))
        return NULL;
    return (NameUseNode*)typ;
}

// Mark a pattern's bare root name, so that name resolution leaves it for
// castPatternBind to look up in the matched value's enum.
//
// A reference at the root is a pattern's check that the matched value is a
// reference ('&Circle', castPatternAdoptRef); the retired spelling of a managed
// one, '+R-perm T', is refused.
void castPatternMark(INode *typ) {
    // A pattern names only the variant: the matched value supplies the managed
    // reference, its region and its permission, so '+Rc-mut Circle' is refused where
    // it is written, and a reference to a managed region need not be spelled
    if (typ && (typ->tag == RefTag || typ->tag == VirtRefTag) && ((RefNode*)typ)->plusSpelled) {
        ((RefNode*)typ)->plusSpelled = 0;
        errorMsgNode(typ, ErrorPatManaged,
            "A pattern names only the variant: the matched value supplies the managed reference and its permission. Write 'Circle', not '+Rc-mut Circle'.");
    }
    NameUseNode *name = castPatternName(typ, NULL);
    if (name)
        name->flags |= FlagPattern;
}

// Is this pattern's root name still waiting to be bound against the matched value?
int castPatternPending(INode *typ) {
    NameUseNode *name = castPatternName(typ, NULL);
    return name != NULL && (name->flags & FlagPattern);
}

// The enum of the value a pattern is matched against, reached through a
// reference, or NULL when that value is not of an enum. A variant is not one:
// the value is already narrowed, and its variants are nobody's.
static StructNode *castMatchedEnum(INode *exp) {
    if (!isExpNode(exp))
        return NULL;
    INode *type = iexpGetTypeDcl(exp);
    if (type->tag == RefTag || type->tag == VirtRefTag)
        type = itypeGetTypeDcl(((RefNode*)type)->vtexp);
    if (type->tag != StructTag || !(type->flags & EnumType))
        return NULL;
    return (StructNode*)type;
}

// The variant of this name among an enum's variants, or NULL. 'derived' is the
// list, not the enum's namespace: an instance of a generic enum lists its own
// instantiated variants there (genericMemoize), and an extension lists its
// copies of its base's variants ahead of its own.
static INode *castEnumVariant(StructNode *enumdcl, Name *name) {
    if (enumdcl == NULL || enumdcl->derived == NULL)
        return NULL;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(enumdcl->derived, cnt, nodesp)) {
        if (((StructNode*)*nodesp)->namesym == name)
            return *nodesp;
    }
    return NULL;
}

// A variant narrowed to by a bare name keeps the lifetimes the matched value's enum is
// written with ('E['=a]'): the variant's fields are the enum's, so a key it holds is of the
// brand the value carries, not of a brand not known. A generic's type arguments come with
// the instance (the variant is already its own).
static void castPatternAdoptLifetimes(NameUseNode *name, INode *exp) {
    if (!lifeInvariantSeen || name->lifeuse != NULL)
        return;
    INode *type = ((IExpNode*)exp)->vtype;
    while (type && (type->tag == RefTag || type->tag == VirtRefTag))
        type = ((RefNode*)type)->vtexp;
    while (type && type->tag == AliasDclTag)
        type = ((AliasDclNode*)type)->target;
    if (type == NULL || type->tag != NameUseTag || ((NameUseNode*)type)->lifeuse == NULL
        || (((NameUseNode*)type)->lifeuse->names == NULL && ((NameUseNode*)type)->lifeuse->typeargs == NULL))
        return;
    name->lifeuse = ((NameUseNode*)type)->lifeuse;
}

// Bind a pattern's bare root name against the value being matched. A variant of
// that value's enum is what the name means, whatever it means lexically, so
// 'Red' on a 'Lamp' is the Lamp's 'Red' while a 'use' of another enum with a 'Red'
// is in force. Only a name the enum has no variant of keeps its lexical meaning.
// Because the enum's list is consulted, the matched value also supplies a
// generic variant's type arguments: on an 'Option[i32]', 'Some' is 'Some[i32]'.
// A name written with arguments is taken lexically, since the list holds
// instances and the arguments would be applied to one.
//
// The 'is' test and the conversion that binds a matched value share one type
// node, so whichever is checked first binds it for both. A clone -- a generic
// instance's body, a default method's copy -- copies the node once per holder,
// and then each binds its own, to the same answer. Only the 'is' test reports:
// the conversion is checked after it and would only say it again.
//
// Returns 0 when the pattern names nothing to narrow to, reported, and there is
// no type to check.
//
// The 'Some' of the walk written for 'yield each src' (NameUseNode's 'yieldeach')
// is read against what the source's 'next' answers: of a generator that ends with
// a value, its 'Yielded', the walk leaving on anything else. Anything else that
// answers has to be an Option, with its 'None'
static void castPatternYieldEach(NameUseNode *name, StructNode *enumdcl, int report) {
    if (enumdcl == NULL)
        return;     // no enum at all, which the pattern's own binding reports
    if (!eachIsCore((INode*)enumdcl, "GeneratorStep", 13)) {
        if (report && !castEnumVariant(enumdcl, noneName))
            errorMsgNode((INode*)name, ErrorEachItem,
                "'yield each' hands on what its source's 'next' gives, an Option, 'Some' item or 'None' when there are no more, and this one answers %s.",
                itypeName((INode*)enumdcl));
        return;
    }
    if (report && name->yieldeach == YieldEachKeeps) {
        char endtype[128];
        endtype[0] = '\0';
        INode *ended = castEnumVariant(enumdcl, nametblFind("Ended", 5));
        FieldDclNode *held = ended ? structTypeVariantField((StructNode*)ended) : NULL;
        if (held)
            itypeSpellCat(endtype, sizeof(endtype), held->vtype, 0);
        errorMsgNode((INode*)name, ErrorEachEnd,
            "This source ends with a value of type %s, and this generator ends with its own ('ends'), so the end would be lost here: write 'yield each src else let end {...}' to hand it on, or 'else {}' to drop it on purpose.",
            endtype);
    }
    name->namesym = nametblFind("Yielded", 7);
}

static int castPatternBindName(CastNode *node, int report) {
    int hasargs;
    NameUseNode *name = castPatternName(node->typ, &hasargs);
    if (name == NULL)
        return 1;
    if (name->flags & FlagPattern) {
        name->flags &= 0xFFFF - FlagPattern;
        StructNode *enumdcl = castMatchedEnum(node->exp);
        if (name->yieldeach)
            castPatternYieldEach(name, enumdcl, report);
        INode *variant = castEnumVariant(enumdcl, name->namesym);
        if (variant && !hasargs) {
            name->dclnode = variant;
            castPatternAdoptLifetimes(name, node->exp);
        }
        else if (name->dclnode == NULL) {
            if (report && variant)
                errorMsgNode((INode*)name, ErrorPatArgs,
                    "%s is a variant of the enum being matched, and that value supplies its type arguments. Drop the arguments, or name the variant through its enum, as %s.%s.",
                    &name->namesym->namestr, &enumdcl->namesym->namestr, &name->namesym->namestr);
            else if (report)
                errorMsgNode((INode*)name, ErrorUnkName, "The name %s does not refer to a declared name",
                    &name->namesym->namestr);
            name->dclnode = errorType;
        }
        else if (isExpNode(name)) {
            if (report)
                errorMsgNode((INode*)name, ErrorNotType,
                    "%s is not a type, so a pattern cannot narrow to it.", &name->namesym->namestr);
            name->dclnode = errorType;
        }
    }
    return name->dclnode != errorType;
}

// A pattern names only the variant [topic 6a]: the matched value supplies the
// reference kind, region and permission. Matched against a reference -- a borrow of
// any permission, or an owning reference into a managed region ('Rc[mut, Shape]') --
// a pattern that names a type, 'Circle', is the same reference to it: '&imm Circle',
// 'Rc[mut, Circle]'. A pattern that is written as a reference, '&Circle', is that
// check instead, and stays what it was written (castIsTypeCheck refuses it where it
// disagrees with the matched value in kind, region or permission). The 'is' test and
// the conversion that binds each do this to their own copy of the pattern.
static void castPatternAdoptRef(CastNode *node) {
    INode *typ = node->typ;
    if (typ == NULL || typ == errorType || typ == unknownType)
        return;
    int isname = isNameUseNode(typ);
    if (!isname && !(typ->tag == FnCallTag && (typ->flags & FlagIndex)))
        return;
    if (!isTypeNode(typ) || itypeIsManagedRefType(typ) || !isExpNode(node->exp))
        return;
    // An alias of a reference type is written as one
    if (isname) {
        INode *named = itypeGetTypeDcl(typ);
        if (named->tag == RefTag || named->tag == VirtRefTag)
            return;
    }
    INode *fromtype = iexpGetTypeDcl(node->exp);
    if (fromtype->tag != RefTag && fromtype->tag != VirtRefTag)
        return;
    RefNode *from = (RefNode*)fromtype;
    // A '&uni' held where others reach it is not adopted as '&uni': the pattern
    // takes what the path allows
    INode *adopted = from->perm;
    if (borrowUniSharedPlace(node->exp, adopted))
        adopted = newPermUseNode(iexpReachWrites(node->exp) ? mutPerm : roPerm);
    // A trait on an enum's reference is a virtual reference built from the variant [topic 7]:
    // only a borrow of the enum can lend one. (Another matched reference keeps the bare name,
    // which castTraitBind refuses where the pattern binds.)
    // (a generic trait's instance, 'Boxed[i32]', is named through its callee)
    INode *root = isname ? typ : ((FnCallNode*)typ)->objfn;
    if (root != NULL && isNameUseNode(root) && castMatchedEnum(node->exp) != NULL) {
        INode *named = itypeGetTypeDcl(root);
        if (named->tag == StructTag && (named->flags & TraitType) && !(named->flags & EnumType)) {
            if (fromtype->tag == RefTag && itypeGetTypeDcl(from->region) == borrowRef)
                node->typ = (INode*)newRefNodeFull(VirtRefTag, typ, from->region, adopted, typ);
            return;
        }
    }
    // A virtual reference narrows to the reference it was made from
    node->typ = (INode*)newRefNodeFull(RefTag, typ, from->region, adopted, typ);
}

static int castPatternBind(CastNode *node, int report) {
    if (!castPatternBindName(node, report))
        return 0;
    castPatternAdoptRef(node);
    return 1;
}

static void castSumInterior(CastNode *node, RefNode *from, RefNode *to);

// ---- Trait patterns on an enum [topic 7] ----
//
// 'case let Measured(m)' on an enum matches every variant that complies with the trait. It is
// a test of those variants' tags (no run-time cost beyond the tags), counts toward
// exhaustiveness as the variants it names, and binds a virtual reference to the trait built
// from the variant the matched reference points at, its vtable chosen by the tag. Only a
// closed family can say which values comply, so an open trait has no trait patterns.

// The trait a pattern names, or NULL when it names anything else: an enum, a variant, a
// type that is not a struct, or a name not yet bound. A reference written around it is looked through.
static StructNode *castPatternTrait(INode *typ) {
    if (typ == NULL || typ == errorType || typ == unknownType || castPatternPending(typ) || !isTypeNode(typ))
        return NULL;
    if (typ->tag == RefTag || typ->tag == VirtRefTag)
        typ = ((RefNode*)typ)->vtexp;
    if (typ == NULL || !isTypeNode(typ))
        return NULL;
    INode *dcl = itypeGetTypeDcl(typ);
    if (dcl->tag != StructTag || !(dcl->flags & TraitType) || (dcl->flags & EnumType))
        return NULL;
    return (StructNode*)dcl;
}

// A variant complies with a trait when it can be viewed through it: it declares the trait with
// 'is' or has what it requires, as a generic's 'where T is Trait' asks, and its methods fit a
// vtable's slots. Asking registers the variant's vtable for the trait. A method over the whole enum
// ('self: &Lamp') is one function, with no slot in any variant's vtable, so it makes no variant comply.
static int castVariantComplies(StructNode *variant, StructNode *trait) {
    if (variant->tag != StructTag)
        return 0;
    return genericTypeIs((INode*)variant, trait) && structVirtRefMatches(trait, variant) != NoMatch;
}

// The variants of an enum that comply with a trait, in the enum's order
static Nodes *castTraitVariants(StructNode *enumdcl, StructNode *trait) {
    Nodes *found = newNodes(enumdcl->derived->used);
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(enumdcl->derived, cnt, nodesp)) {
        if (castVariantComplies((StructNode*)*nodesp, trait))
            nodesAdd(&found, *nodesp);
    }
    return found;
}

uint32_t castIsVariants(CastNode *isnode, StructNode *enumdcl, uint8_t *has) {
    uint32_t found = 0;
    INode *single = isnode->variants ? NULL : itypeGetDerefTypeDcl(isnode->typ);
    INode **nodesp;
    uint32_t cnt, k = 0;
    for (nodesFor(enumdcl->derived, cnt, nodesp)) {
        int named = *nodesp == single;
        if (isnode->variants) {
            INode **namedp;
            uint32_t namedcnt;
            for (nodesFor(isnode->variants, namedcnt, namedp))
                named = named || *namedp == *nodesp;
        }
        if (named) {
            has[k] = 1;
            ++found;
        }
        ++k;
    }
    return found;
}

// The test of a trait pattern: the variants that comply, and the pattern as it may be written.
// Returns 1 when this is a trait pattern on an enum, whether or not it is well formed.
static int castTraitIsCheck(CastNode *node) {
    StructNode *trait = castPatternTrait(node->typ);
    StructNode *enumdcl = trait ? castMatchedEnum(node->exp) : NULL;
    if (enumdcl == NULL)
        return 0;
    INode *fromtype = iexpGetTypeDcl(node->exp);
    // The pattern names the trait, and the matched value supplies the rest (topic 6a). A plain
    // reference to a trait has no vtable to carry, so one written is refused; a virtual one is
    // the check that the matched value agrees with it
    if (node->typ->tag == RefTag) {
        errorMsgNode(node->typ, ErrorPatTraitBind,
            "A trait pattern binds a virtual reference built from the variant, not a plain reference to %s. Write %s, or &<%s.",
            &trait->namesym->namestr, &trait->namesym->namestr, &trait->namesym->namestr);
        node->vtype = (INode*)boolType;
        return 1;
    }
    if (node->typ->tag == VirtRefTag) {
        RefNode *to = (RefNode*)node->typ;
        RefNode *from = (RefNode*)fromtype;
        if (fromtype->tag != RefTag || itypeGetTypeDcl(from->region) != borrowRef) {
            errorMsgNode(node->typ, ErrorPatTraitBind,
                "A trait pattern written as a virtual reference needs the matched value to be a borrowed reference: match a borrow of the value, '&s', and the pattern is %s.",
                &trait->namesym->namestr);
            return 1;
        }
        if (!itypeIsSame(from->region, to->region) || permMatches(to->perm, from->perm) == NoMatch) {
            errorMsgNode(node->typ, ErrorInvType, "Reference region/permission won't downcast safely this way");
            return 1;
        }
        // As a variant's pattern: no '&uni' or '&imm' from a '&uni' others reach
        if (borrowUniSharedRefused(node->exp, to->perm)
            || borrowUniReadPathRefused(node->exp, to->perm))
            return 1;
    }
    Nodes *variants = castTraitVariants(enumdcl, trait);
    if (variants->used == 0) {
        errorMsgNode(node->typ, ErrorPatTraitNone,
            "No variant of %s complies with %s, so this pattern can never match. A variant complies when it declares %s with 'is' or has what it requires; a method over the whole enum (a receiver named %s) belongs to no variant.",
            &enumdcl->namesym->namestr, &trait->namesym->namestr, &trait->namesym->namestr, &enumdcl->namesym->namestr);
        return 1;
    }
    node->variants = variants;
    return 1;
}

// A bound pattern's conversion when the pattern names a trait: the virtual reference to it built
// from the matched reference, its vtable chosen by the variant's tag. The matched value must be
// a borrowed reference, since a virtual reference is one. Returns 1 when this is a trait pattern.
static int castTraitBind(CastNode *node) {
    StructNode *trait = castPatternTrait(node->typ);
    StructNode *enumdcl = trait ? castMatchedEnum(node->exp) : NULL;
    // A trait named on a virtual reference to an open trait, which the test refuses
    // (ErrorPatTrait): the variable it would bind says nothing more
    if (trait && enumdcl == NULL && isExpNode(node->exp) && iexpGetTypeDcl(node->exp)->tag == VirtRefTag
        && !(itypeGetTypeDcl(((RefNode*)iexpGetTypeDcl(node->exp))->vtexp)->flags & HasTagField)) {
        node->vtype = errorType;
        return 1;
    }
    if (enumdcl == NULL)
        return 0;
    INode *fromtype = iexpGetTypeDcl(node->exp);
    if (node->typ->tag == RefTag) {      // the test has refused it
        node->vtype = errorType;
        return 1;
    }
    if (node->typ->tag != VirtRefTag) {
        errorMsgNode(node->typ, ErrorPatTraitBind,
            "%s is a trait, so this pattern binds a virtual reference to it, and only a borrowed reference can lend one. Match a borrow of the value, 'match &s' or 'match &mut s', or test with 'case is %s' and bind nothing.",
            &trait->namesym->namestr, &trait->namesym->namestr);
        node->vtype = errorType;
        return 1;
    }
    RefNode *from = (RefNode*)fromtype;
    RefNode *to = (RefNode*)node->typ;
    if (fromtype->tag != RefTag || castTraitVariants(enumdcl, trait)->used == 0) {
        node->vtype = errorType;     // the test has said so
        return 1;
    }
    // An enum laid out as a pointer, null standing for its empty variant, has no tag to choose
    // a vtable by (and a reference to one converts to no virtual reference either)
    if (structPointerField(enumdcl) != NULL) {
        errorMsgNode(node->typ, ErrorPatTraitBind,
            "%s is laid out as a pointer, with no tag to say which variant's vtable a virtual reference to %s would carry. Test with 'case is %s', or bind the variants that comply.",
            &enumdcl->namesym->namestr, &trait->namesym->namestr, &trait->namesym->namestr);
        node->vtype = errorType;
        return 1;
    }
    node->flags |= FlagTraitBind;
    node->vtype = iexpCoerceType(node->exp, node->typ);
    // The collection rule: the variant could change under a reference others share
    castSumInterior(node, from, to);
    return 1;
}

// Create the test for a value alone as a match pattern, positioned on the value.
// A bare name is marked as an 'is' pattern's root is, so that name resolution
// leaves it unbound when it has no lexical meaning: it may be a variant of the
// matched value's enum. Only a bare name: marking the root of '&x' would keep it
// a reference type rather than a borrow.
CastNode *newMatchValueNode(INode *matchee, INode *value) {
    CastNode *node = newIsNode(matchee, value);
    if (value)  // NULL where parseTerm refused the pattern and reported it
        inodeLexCopy((INode*)node, value);
    node->flags |= FlagMatchValue;
    if (value && isNameUseNode(value))
        value->flags |= FlagPattern;
    return node;
}

// Type check a value alone as a match pattern ('case 2', 'case K', 'case Circle').
// A value alone means equality with the matched value, but a bare name is asked
// of the matched value's enum first, as an 'is' pattern's is: a variant of it
// makes this the 'is' test the node already is, and castIsTypeCheck binds it.
// Anything else is a value, and the node is replaced by 'matched == value',
// positioned on the value and checked as any comparison is. A type is no value,
// and the author is told to write 'is' if narrowing is what was meant.
void castMatchValueTypeCheck(TypeCheckState *pstate, INode **nodep) {
    CastNode *node = (CastNode*)*nodep;
    node->flags &= 0xFFFF - FlagMatchValue;
    iexpTypeCheckAny(pstate, &node->exp);
    INode *value = node->typ;
    if (isNameUseNode(value) && (value->flags & FlagPattern)) {
        NameUseNode *name = (NameUseNode*)value;
        if (castEnumVariant(castMatchedEnum(node->exp), name->namesym)) {
            castIsTypeCheck(pstate, node);
            return;
        }
        name->flags &= 0xFFFF - FlagPattern;
        if (name->dclnode == NULL) {
            errorMsgNode(value, ErrorUnkName, "The name %s does not refer to a declared name",
                &name->namesym->namestr);
            node->typ = errorType;
            return;
        }
    }
    if (isTypeNode(value)) {
        // A variant named through its enum alone, 'Shape.Circle', means 'is' as the
        // variant bare does [topic 6b]
        INode *dcl = (value->flags & FlagQualified) ? itypeGetTypeDcl(value) : NULL;
        StructNode *base = dcl && dcl->tag == StructTag ? structBaseTraitDcl((StructNode*)dcl) : NULL;
        if (base != NULL && base->tag == StructTag && (base->flags & EnumType)) {
            castIsTypeCheck(pstate, node);
            return;
        }
        errorMsgNode(value, ErrorPatType,
            "A type alone is not a pattern: a value alone is compared with the matched value, as by '=='. Write 'is' before the type to narrow to it.");
        node->typ = errorType;
        return;
    }
    FnCallNode *eqnode = newFnCallOpnameLower(value, node->exp, eqName, 2);
    nodesAdd(&eqnode->args, value);
    *nodep = (INode*)eqnode;
    inodeTypeCheckAny(pstate, nodep);
}

// Serialize cast
void castPrint(CastNode *node) {
    inodeFprint(node->tag==CastTag? "(cast, " : "(is, ");
    inodePrintNode(node->typ);
    inodeFprint(", ");
    inodePrintNode(node->exp);
    inodeFprint(")");
}

// Name resolution of cast node
void castNameRes(NameResState *pstate, CastNode *node) {
    inodeNameRes(pstate, &node->exp);
    // A pattern's conversion holds the type node of the 'is' test before it,
    // which that test resolved. A second resolution is not idempotent: a reference
    // whose referent names no type has been turned into a borrow, which has no
    // name resolution of its own.
    if (!(node->flags & FlagMatchBind))
        inodeNameRes(pstate, &node->typ);
    // A path, 'Shape.Circle', collapses by replacing the node that held it
    // (fnCallNameResPath), so only the test's own slot received the name it
    // collapsed to. This one still holds the hop, and takes its member, which
    // is that name.
    else if (node->typ->tag == FnCallTag) {
        INode *member = ((FnCallNode*)node->typ)->methfld;
        if (member && isNameUseNode(member) && (member->flags & FlagQualified))
            node->typ = member;
    }
}

// A reference of any kind: a borrow, a slice, an owner, a virtual reference
static int castIsRefKind(INode *type) {
    return type->tag == RefTag || type->tag == ArrayRefTag || type->tag == VirtRefTag;
}

// The name a permission is written with, for a message
static char *castPermName(INode *perm) {
    INode *dcl = itypeGetTypeDcl(perm);
    if (dcl->tag == PermTag && ((PermNode*)dcl)->namesym)
        return &((PermNode*)dcl)->namesym->namestr;
    if (dcl->tag == StructTag && ((StructNode*)dcl)->namesym)
        return &((StructNode*)dcl)->namesym->namestr;
    return "?";
}

// 'as' from one reference to another: reinterpretation is trusted, but a
// reference's permission is what flow and the race checks rest on, so between
// references it may only be a legal coercion (safe-types.html#as, "Reinterpretation: as"):
// the permission is the same or a supertype of the
// source's, the same check an implicit coercion asks (permMatches). Anything
// else needs 'trust', which does not lift the refusal yet (but for a defaulted 'imm', below). A pointer 'as' a reference, which
// is where library code trusts memory it manages, and a reference 'as' a
// pointer are not asked. Returns whether it reported.
static int castRefPermCheck(CastNode *node, INode *fromtype, INode *totype) {
    if (!castIsRefKind(fromtype) || !castIsRefKind(totype))
        return 0;
    INode *fromperm = ((RefNode*)fromtype)->perm;
    INode *toperm = ((RefNode*)totype)->perm;
    if (permIsSame(toperm, fromperm) || permMatches(toperm, fromperm) != NoMatch)
        return 0;
    // The one case let through, until 'trust' is built: a 'ro' reference made
    // the 'imm' a type declaring Immutable gives a reference that writes no
    // permission, 'bytes as &str', 'p as Uni[str]' (lib-string.html#bytes, "Text and bytes").
    // The permission is the type's default, not written: a
    // written '&imm' (or '&imm str') is checked as any other. It promises that
    // nothing changes the bytes while the text is used, and that they are text,
    // neither of which is checked.
    if (itypeGetTypeDcl(fromperm) == (INode*)roPerm && itypeGetTypeDcl(toperm) == (INode*)immPerm
        && ((RefNode*)totype)->permImmDefault)
        return 0;
    errorMsgNode(node->exp, ErrorCastPerm,
        "`as` changes the reference's permission from %s to %s, which is not a coercion. Between references `as` may only be a legal coercion (`uni` to `mut`, `imm` or `&`; `mut` or `imm` to `&`); anything else needs `trust`, which does not lift this refusal yet.%s",
        castPermName(fromperm), castPermName(toperm),
        itypeGetTypeDcl(fromperm) == (INode*)roPerm && itypeGetTypeDcl(toperm) == (INode*)immPerm
            ? " (The one exception is a type declaring Immutable, whose reference with no permission written is `imm`: `bytes as &str`.)" : "");
    return 1;
}

// Between references 'as' keeps the region or lends: the region is the source's,
// or the result is a borrow, which is all a coercion does (regionMatches).
// A borrow made an owner, or one region's owner made another's, forges an owner:
// it would release memory it never held, or by another region's rules. That
// needs 'trust', which does not lift the refusal yet. A pointer 'as' a reference is not asked,
// as for the permission. Returns whether it reported.
static int castRefRegionCheck(CastNode *node, INode *fromtype, INode *totype) {
    if (!castIsRefKind(fromtype) || !castIsRefKind(totype))
        return 0;
    INode *fromregion = ((RefNode*)fromtype)->region;
    INode *toregion = ((RefNode*)totype)->region;
    // A region already refused (refRegionCheck) has said so
    if (fromregion == errorType || toregion == errorType
        || regionMatches(toregion, fromregion, Coercion) != NoMatch)
        return 0;
    if (itypeGetTypeDcl(fromregion) == borrowRef)
        errorMsgNode(node->exp, ErrorCastPerm,
            "`as` makes an owner from a borrow, which is not a coercion; that needs `trust`, which does not lift this refusal yet.");
    else {
        // Each call of itypeName reuses its buffer, so the first is copied
        char toname[200];
        snprintf(toname, sizeof(toname), "%s", itypeName(toregion));
        errorMsgNode(node->exp, ErrorCastPerm,
            "`as` makes an owner of region %s from an owner of region %s, which is not a coercion; that needs `trust`, which does not lift this refusal yet.",
            toname, itypeName(fromregion));
    }
    return 1;
}

// A struct, an enum or a char made by 'as' from something that is not a coercion
// to it is refused. Their values are more than their bits: a struct has private
// fields and may hold a reference, an enum has a tag that names its variant, a
// char is a code point. Only a coercion that changes just the type is safe (a
// variant as its enum, or a type as itself); anything else is for 'trust', which
// does not lift the refusal yet. Returns whether it reported.
static int castRecastTargetCheck(CastNode *node, INode *fromtype, INode *totype) {
    int ischar = totype == (INode*)charType;
    if (totype->tag != StructTag && !ischar)
        return 0;
    INode *srctype = ((IExpNode*)node->exp)->vtype;
    TypeCompare result = itypeMatches(node->typ, srctype, Coercion);
    if (result == EqMatch || result == CastSubtype)
        return 0;
    char *tonm = itypeName(node->typ);
    char *fromnm = itypeName(srctype);
    if (ischar)
        errorMsgNode(node->exp, ErrorAsTarget,
            "`as` may not make a char from %s: a char is a code point, and `as` only recasts, as a coercion does. Convert with `char.from(x)`; any other reinterpretation needs `trust`, which does not lift this refusal yet.",
            fromnm);
    else if (fromtype->tag == StructTag && (fromtype->flags & EnumType) && !(totype->flags & EnumType))
        errorMsgNode(node->exp, ErrorAsTarget,
            "`as` may not make %s from the enum %s: nothing checks that the value is that variant. Match the enum with a pattern (`case let`) to reach a variant; any other reinterpretation needs `trust`, which does not lift this refusal yet.",
            tonm, fromnm);
    else
        errorMsgNode(node->exp, ErrorAsTarget,
            "`as` may not make %s from %s: only a coercion that changes just the type, such as a variant as its enum, is a recast. Make the value with a constructor or a method; any other reinterpretation needs `trust`, which does not lift this refusal yet.",
            tonm, fromnm);
    return 1;
}

// May 'as' widen an owner of an enum's variant to an owner of the enum? A
// store through the wider owner may put another variant there, so no other
// holder may still take it for this one: the source is 'uni', the only holder,
// which the cast moves; or the enum is '@unsized', which has no store of a
// whole value (ErrorNoSize)
static int castOwnerWidens(RefNode *from, RefNode *to) {
    if (from->tag != RefTag || to->tag != RefTag)
        return 0;
    INode *todcl = itypeGetTypeDcl(to->vtexp);
    if (todcl->tag != StructTag || !(todcl->flags & EnumType)
        || itypeMatches(to->vtexp, from->vtexp, Regref) != CastSubtype)
        return 0;
    return !(todcl->flags & SameSize) || itypeGetTypeDcl(from->perm) == (INode*)uniPerm;
}

// Some written 'as' between references take only what the reference converts to
// where it is written:
// - one that makes an owner, whatever its permission: an owner releases what it
//   holds as the type it names;
// - one that makes a borrow that writes ('&mut', '&uni', '&mut1'; a lock
//   permission's too): through any other type a store could put there a value
//   the place does not hold, while another view of it reads it as before;
// - one that makes a read-only borrow, where what is viewed, or what it is
//   viewed as, holds an owner at any depth: a copy taken through the borrow
//   would be an owner of a type the value is not.
// Beyond coercions, an owner widens a variant to its enum where castOwnerWidens
// allows, and bytes are made 'str' ('str' is Immutable, so nothing is stored
// through it). Other read-only borrows are not asked (an SDL event viewed as its
// kind).
// (A recast the compiler builds, as a derived '==' narrows an enum, carries no
// FlagWrittenAs and is not asked either.)
static void castRefViewCheck(CastNode *node, INode *fromtype, INode *totype) {
    if (!(node->flags & FlagWrittenAs) || !castIsRefKind(fromtype) || !castIsRefKind(totype))
        return;
    RefNode *from = (RefNode*)fromtype;
    RefNode *to = (RefNode*)totype;
    int owner = itypeGetTypeDcl(to->region) != borrowRef;
    int writes = permIsLock(to->perm) || (permGetFlags(to->perm) & MayWrite);
    if (!owner && !writes && !itypeHoldsOwner(from->vtexp) && !itypeHoldsOwner(to->vtexp))
        return;
    INode *srctype = ((IExpNode*)node->exp)->vtype;
    TypeCompare result = itypeMatches(node->typ, srctype, Coercion);
    if (result == EqMatch || result == CastSubtype)
        return;
    if (owner && castOwnerWidens(from, to))
        return;
    // '&Array[u8]' is a slice, its element named; the body of one, in an owner
    // such as 'Uni[Array[u8]]', is a reference to 'Array[u8]'
    INode *bytes = from->tag == ArrayRefTag ? from->vtexp
        : from->tag == RefTag && itypeIsArrayBody(from->vtexp) ? itypeLenBodyElem(from->vtexp) : NULL;
    if (bytes && itypeIsSame(bytes, (INode*)u8Type)
        && to->tag == RefTag && itypeGetTypeDcl(to->vtexp) == (INode*)strTypeDcl)
        return;
    char fromname[200] = "";
    char toname[200] = "";
    itypeSpellCat(fromname, sizeof(fromname), srctype, 0);
    itypeSpellCat(toname, sizeof(toname), node->typ, 0);
    errorMsgNode(node->exp, ErrorAsTarget, owner
        ? "`as` may not make '%s' from '%s': `as` makes an owner only of what the reference converts to where it is written, or, widening an enum's variant to the enum, from a 'uni' owner or for an '@unsized' enum, since an owner releases what it holds as the type it names, and another holder may not expect what is stored through it. Reaching the value as another type needs `trust`, which does not lift this refusal yet."
        : writes
        ? "`as` may not make '%s' from '%s': `as` makes a writing borrow only of what the reference converts to where it is written, since a store through any other could put there a value the place does not hold. Reaching the value as another type needs `trust`, which does not lift this refusal yet."
        : "`as` may not make '%s' from '%s': where either type holds an owner, `as` makes a borrow only of what the reference converts to where it is written, since a copy taken through it would be an owner of a type the value is not. Reaching the value as another type needs `trust`, which does not lift this refusal yet.",
        toname, fromname);
}

#define ptrsize 10000
// Give a rough idea of comparable type size for use with type checking reinterpretation casts
uint32_t castBitsize(INode *type) {
    if (type->tag == UintNbrTag || type->tag == IntNbrTag || type->tag == FloatNbrTag) {
        if (type == (INode*)usizeType || type == (INode*)isizeType)
            return ptrsize;
        return ((NbrNode *)type)->bits;
    }
    switch (type->tag) {
    case PtrTag:
        return ptrsize;
    case RefTag:
        // A reference that carries a length is a pointer and a count, a slice's size
        return refIsFat((RefNode *)type) ? ptrsize << 1 : ptrsize;
    case ArrayRefTag:
        return ptrsize << 1;
    default:
        return 0;
    }
}

// Is this type usize or isize, an integer as wide as a pointer?
static int castPtrSizedNbr(INode *type) {
    return type == (INode*)usizeType || type == (INode*)isizeType;
}

// Is this place reached as 'uni': a variable of this function held by value
// (a local, or a parameter taken by value, but not a global, which a callee
// may change), a field or an array element of one, or what a 'uni' reference
// such a place holds points at? Nothing else can reach it while a borrow of it
// made here lives, since the loan walk freezes it.
static int castUniPlace(INode *node) {
    if (isNameUseNode(node) && isExpNode(node)) {
        INode *dcl = ((NameUseNode *)node)->dclnode;
        return dcl && dcl->tag == VarDclTag && ((VarDclNode *)dcl)->scope >= 1
            && !(dcl->flags & FlagStatic);
    }
    switch (node->tag) {
    case FldAccessTag:
    case ArrIndexTag:
    {
        // A reference's field or element is reached through an injected
        // dereference, the case below; a virtual reference's, a slice's or a
        // pointer's is reached with none, and is not reached as 'uni'
        INode *obj = ((FnCallNode *)node)->objfn;
        uint16_t objtag = iexpGetTypeDcl(obj)->tag;
        if (objtag == RefTag || objtag == VirtRefTag || objtag == ArrayRefTag || objtag == PtrTag)
            return 0;
        return castUniPlace(obj);
    }
    case DerefTag:
    {
        INode *ref = ((StarNode *)node)->vtexp;
        INode *reftype = iexpGetTypeDcl(ref);
        return reftype->tag == RefTag && !(permGetFlags(((RefNode *)reftype)->perm) & MayAlias)
            && castUniPlace(ref);
    }
    default:
        return 0;
    }
}

// Is this reference, whatever its permission, the value a 'match' or bound
// 'if' captured in its hidden variable, a borrow made there of a place reached
// as 'uni' ('match &s')? A variable the program names is not asked: a copy of
// it could reach the value another way, which freezing does not see.
static int castBorrowsUni(INode *exp) {
    if (!isNameUseNode(exp) || !isExpNode(exp))
        return 0;
    INode *dcl = ((NameUseNode *)exp)->dclnode;
    if (dcl == NULL || dcl->tag != VarDclTag || !nameIsMatchHolder(((VarDclNode *)dcl)->namesym)
        || ((VarDclNode *)dcl)->value == NULL)
        return 0;
    INode *value = ((VarDclNode *)dcl)->value;
    if (value->tag != BorrowTag || !castUniPlace(((RefNode *)value)->vtexp))
        return 0;
    // A 'mut' borrow is an alias loan: the place has other names while it is held, so it
    // is no longer frozen against a change of variant, and the shape check follows it
    INode *type = iexpGetTypeDcl(value);
    return !(type->tag == RefTag && (permWriterFlags(((RefNode *)type)->perm) & MayAliasWrite));
}

// A reference narrowed from a sum type -- an enum, a tagged trait, an
// 'Option'-shaped enum -- to one of its variants points into the value's
// payload. Changing which variant the value holds rereads that payload as
// another type. So it is the collection rule's case: the narrowing is allowed,
// and refused only if something could change the variant while the narrowed
// reference is used.
//
// Where nothing can, the narrowing needs no more: the reference is 'uni' or 'imm'
// (MayIntRefSum; not 'mut1', permWriterFlags). A read-only borrow made here of a place reached as
// 'uni' -- a local above all -- freezes the place against change by its own name,
// but not against a 'mut' borrow of it made earlier, which is an alias loan and may
// still store another variant. Only the loan walk knows whether one is held, so such
// a narrowing is marked too (FlagNarrowOwnBorrow) and followed only where one is. A
// 'mut' borrow made here is an alias loan itself and is followed like the rest.
// A reference of unseen origin -- a parameter, one reached through
// another reference or a shared owner -- may be one of several, any of which may
// change the variant: the loan walk follows the narrowed reference as it follows a
// borrow into a collection (castSumNarrows, flowpath.c pwNarrowShared), and
// refuses the change that could be made while it is used.
// Is this reference narrowed from an enum, tagged trait or 'Option'-shaped enum to one of
// its variants?
static int castIsSumNarrow(RefNode *from, RefNode *to) {
    StructNode *fromstr = (StructNode *)itypeGetTypeDcl(from->vtexp);
    INode *tostr = itypeGetTypeDcl(to->vtexp);
    return fromstr->tag == StructTag && tostr != (INode *)fromstr && (fromstr->flags & TraitType)
        && (fromstr->flags & (HasTagField | SameSize));
}

// The enum a cast narrows a reference to into one of its variants, whatever the
// reference's permission, else NULL
INode *castNarrowedSum(INode *cast) {
    if (cast->tag != CastTag || (cast->flags & FlagConvert))
        return NULL;
    INode *to = iexpGetTypeDcl(cast);
    INode *from = iexpGetTypeDcl(((CastNode *)cast)->exp);
    if (to->tag != RefTag || from->tag != RefTag || !castIsSumNarrow((RefNode *)from, (RefNode *)to))
        return NULL;
    return itypeGetTypeDcl(((RefNode *)from)->vtexp);
}

// Mark a borrowed reference narrowed into a variant for the loan walk, unless its own
// permission rules out a change of variant
static void castMarkSumNarrow(CastNode *node, RefNode *from, RefNode *to) {
    if (!castIsSumNarrow(from, to) || (permWriterFlags(from->perm) & MayIntRefSum))
        return;
    node->flags |= FlagVariantNarrow;
    if (castBorrowsUni(node->exp))
        node->flags |= FlagNarrowOwnBorrow;
}

// A borrow is followed by the loan walk. An owner narrowed to a variant ('Rc[imm, Shape]'
// to 'Rc[imm, Circle]') is a copy of the owner with another static type [topic 6a]: it
// holds the same allocation, counted one more, and a variant has its enum's address, so
// nothing is adjusted. That is allowed only where no writer can change the variant: no loan
// stands for another owner of the value, so nothing could follow a change through one. An
// owner whose permission lets a writer store another variant ('mut', 'mut1', 'ro', a lock) stays
// refused.
static void castSumInterior(CastNode *node, RefNode *from, RefNode *to) {
    if (!castIsSumNarrow(from, to))
        return;
    if (itypeGetTypeDcl(from->region) != borrowRef) {
        if (permWriterFlags(from->perm) & MayIntRefSum)
            return;
        PermNode *perm = (PermNode *)itypeGetTypeDcl(from->perm);
        errorMsgNode((INode *)node, ErrorBadPerm,
            "A '%s' reference to %s, held by an owner (an 'Rc'), may not be narrowed to a reference into one of its variants: another owner could change which variant it holds while this one is used. Bind the payload by copy, or match through a borrow of the value, a 'uni' or 'imm' reference, or the value.",
            &perm->namesym->namestr, &((StructNode *)itypeGetTypeDcl(from->vtexp))->namesym->namestr);
        return;
    }
    castMarkSumNarrow(node, from, to);
}

// The field of the hidden local holding the matched value, which a variable
// bound to a type-variant's contents reads: 'local.(payload)'
static INode *castPayloadAccess(VarDclNode *local, INode *lexnode) {
    FnCallNode *access = newFnCallLower(lexnode, newNameUseFromDclNode((INode*)local, lexnode), 0);
    access->methfld = (INode*)newMemberUseNode(payloadName);
    inodeLexCopy(access->methfld, lexnode);
    return (INode*)access;
}

// The narrowing of a reference to a reference to one of its enum's variants, made by flow
// typing (narrow.c): a recast, type checked here as a bound pattern's conversion of a
// reference would be, so a reference other references may share is followed by the loan
// walk
CastNode *castNarrowRef(INode *exp, RefNode *to) {
    CastNode *cast = newRecastNode(exp, (INode *)to);
    inodeLexCopy((INode *)cast, exp);
    cast->vtype = (INode *)to;
    cast->flags |= FlagMatchChecked | FlagNarrowCopy;
    castSumInterior(cast, (RefNode *)iexpGetTypeDcl(exp), to);
    return cast;
}

// Is a variant plain data: nothing in it to move, finalize, count or trace? Reading
// its bytes out of a place is a copy of it, and the place keeps its own.
static int castVariantIsPlain(StructNode *variant) {
    INode *type = (INode *)variant;
    return !itypeIsMove(type) && !itypeNeedsFinal(type) && !itypeHoldsTraced(type)
        && !flowIsRcRef(type) && !flowHeldCounted(type);
}

// A guard's binding reads the matched value before the arm is chosen, so it takes
// nothing from it, whether it is a place or held in a hidden variable. What the pattern binds is copied if it is plain data, and where it
// moves (an owner) the guard is shown it through a read-only borrow of the value, so
// that a guard which fails leaves the place whole for the cases after it. The
// pattern's type node is the 'is' test's, bound by the test before the guard.
static void castGuardBorrow(CastNode *cast) {
    if (!(cast->flags & FlagMatchGuardBind) || castPatternPending(cast->typ) || !isTypeNode(cast->typ))
        return;
    INode *variant = itypeGetTypeDcl(cast->typ);
    if (variant->tag != StructTag || castVariantIsPlain((StructNode *)variant))
        return;
    INode *place = cast->exp;
    RefNode *borrow = newRefNodeFull(BorrowTag, place, borrowRef, newPermUseNode(roPerm), place);
    RefNode *reftype = newRefNodeFull(RefTag, place, borrowRef, newPermUseNode(roPerm), cast->typ);
    cast->exp = (INode *)borrow;
    cast->typ = (INode *)reftype;
    cast->vtype = (INode *)reftype;
}

// An arm that binds a payload that is plain data copies it, and the matched place it
// came from stays whole: the hidden variable the arm takes the place into holds the
// variant alone, a copy of its leading bytes. Where the variant owns something, the
// whole place moves into the variable, as a binding that moves always has.
static void castArmCopies(CastNode *cast, StructNode *variant) {
    // (Anything else, flow must move or count: a conversion's value is a temporary
    // to it, which would leave that undone)
    if (!castVariantIsPlain(variant) || !isNameUseNode(cast->exp))
        return;
    NameUseNode *armuse = (NameUseNode *)cast->exp;
    if (armuse->dclnode == NULL || armuse->dclnode->tag != VarDclTag || !(armuse->dclnode->flags & FlagMatchArm))
        return;
    VarDclNode *arm = (VarDclNode *)armuse->dclnode;
    if (arm->value == NULL || !isExpNode(arm->value))
        return;
    CastNode *take = newConvCastNode(arm->value, (INode *)variant);
    inodeLexCopy((INode *)take, arm->value);
    take->vtype = (INode *)variant;
    arm->value = (INode *)take;
    arm->vtype = (INode *)variant;
    armuse->vtype = (INode *)variant;
}

// The permission a binding through an owning virtual reference borrows with: the owner's
// as a borrow may hold it ('uni' and 'mut' lend 'mut', 'imm' lends 'imm', anything else
// 'ro'), and no more than the path to the owner gives: an owner reached through a borrow
// that only reads lends only '&' of its value (borrowOwnerLendRefused).
static PermNode *castOwnerLendPerm(INode *place, RefNode *owner) {
    INode *ownerperm = itypeGetTypeDcl(owner->perm);
    if (ownerperm->tag != PermTag || permIsLock(ownerperm))
        return roPerm;
    if (ownerperm == (INode*)immPerm)
        return immPerm;
    if (!(permGetFlags(ownerperm) & MayWrite))
        return roPerm;
    if (isExpNode(place) && iexpIsLval(place) && iexpPathThroughBorrow(place)) {
        INode *lvalperm = (INode*)uniPerm;
        uint16_t scope = 0;
        iexpGetLvalInfo(place, &lvalperm, &scope);
        if (!(permGetFlags(itypeGetTypeDcl(lvalperm)) & MayWrite))
            return roPerm;
    }
    return mutPerm;
}

// A bound pattern naming a concrete type, matched against an OWNING virtual reference
// ('Uni[Error]', 'Rc[Shape]'), binds a borrow of the value as that type, never the owner
// (Rust's downcast_ref and downcast_mut): what the conversion reads is lent from the owner
// as a borrowed virtual reference ('&<mut Error'), which then narrows as a borrowed one does.
// Where the arm took the matched place into a hidden variable of its own, that variable
// holds the borrow instead of the owner, so the place is lent, not moved; a value the
// match's own hidden variable holds is lent from it. The pattern becomes the borrow the
// binding is, so castPatternAdoptRef and castGuardBorrow leave it as it is.
//
// The matched value is a name here, a hidden variable already checked, whose type is read
// from its declaration; the conversion itself is checked after this.
static void castOwnerVirtLend(CastNode *cast) {
    if (!isNameUseNode(cast->exp))
        return;
    NameUseNode *use = (NameUseNode*)cast->exp;
    if (use->dclnode == NULL || use->dclnode->tag != VarDclTag)
        return;
    VarDclNode *held = (VarDclNode*)use->dclnode;
    if (held->vtype == NULL || held->vtype == unknownType || !isTypeNode(held->vtype))
        return;
    INode *fromtype = itypeGetTypeDcl(held->vtype);
    if (fromtype->tag != VirtRefTag || itypeGetTypeDcl(((RefNode*)fromtype)->region) == (INode*)borrowRef)
        return;
    RefNode *owner = (RefNode*)fromtype;
    use->vtype = held->vtype;
    // In a clone (a generic instance's body) the conversion's copy of the pattern is
    // still marked: bind it here, quietly, as its own check would (the test reports)
    if (castPatternPending(cast->typ) && !castPatternBindName(cast, 0))
        return;
    // A pattern written with type arguments is not yet the type it names, and is left
    if (!(isNameUseNode(cast->typ) || cast->typ->tag == StructTag) || !isTypeNode(cast->typ))
        return;
    INode *target = itypeGetTypeDcl(cast->typ);
    if (target->tag != StructTag || (target->flags & TraitType))
        return;
    // The arm's own variable takes the place: it lends from the place instead
    int arm = (held->flags & FlagMatchArm) && held->value && isExpNode(held->value);
    INode **lent = arm ? &held->value : &cast->exp;
    PermNode *perm = castOwnerLendPerm(*lent, owner);
    RefNode *vref = newRefNodeFull(VirtRefTag, *lent, borrowRef, newPermUseNode(perm), owner->vtexp);
    if (arm) {
        if (!iexpCoerce(lent, (INode*)vref))
            return;
        held->vtype = ((IExpNode*)held->value)->vtype;
        use->vtype = held->vtype;
    }
    else {
        use->vtype = held->vtype;
        if (!iexpCoerce(lent, (INode*)vref))
            return;
        // The lending recast is built typed, and is not checked again as a
        // reinterpretation when the conversion checks what it reads
        if ((*lent)->tag == CastTag)
            (*lent)->flags |= FlagMatchChecked;
    }
    cast->typ = (INode*)newRefNodeFull(RefTag, cast->typ, borrowRef, newPermUseNode(perm), cast->typ);
}

int castBindProject(TypeCheckState *pstate, VarDclNode *var) {
    CastNode *cast = (CastNode*)var->value;
    if ((cast->flags & FlagMatchChecked) || pstate->extend == NULL || pstate->extend->var != var)
        return 0;
    castOwnerVirtLend(cast);
    castGuardBorrow(cast);
    // The conversion is checked here, once, as the variable would have checked it:
    // what it narrows to says whether the pattern named a variant declared as a type
    // (a second check would find the conversion already made, which castTypeCheck
    // leaves for a plain narrowing, and read it as a reinterpretation)
    iexpTypeCheckAny(pstate, &var->value);
    cast->flags |= FlagMatchChecked;
    INode *type = cast->vtype;
    if (type == errorType || type == unknownType || !isTypeNode(type))
        return 0;
    type = itypeGetTypeDcl(type);
    if (type->tag == StructTag)
        castArmCopies(cast, (StructNode *)type);
    INode *target = (type->tag == RefTag || type->tag == VirtRefTag)
        ? itypeGetTypeDcl(((RefNode*)type)->vtexp) : type;
    if (target->tag != StructTag || !structIsTypeVariant((StructNode*)target))
        return 0;
    StructNode *variant = (StructNode*)target;

    // The matched value under the variant's name, in a local of its own that the
    // variable's initializer reads from
    VarDclNode *alias = newVarDclFull(matchAliasName, VarDclTag, unknownType, (INode*)immPerm, (INode*)cast);
    inodeLexCopy((INode*)alias, (INode*)var);
    alias->scope = var->scope;
    varDclTypeCheck(pstate, alias);
    alias->flags |= TypeChecked;

    INode *contents = castPayloadAccess(alias, (INode*)var);
    if (type->tag == RefTag || type->tag == VirtRefTag) {
        RefNode *ref = (RefNode*)type;
        if (itypeGetTypeDcl(ref->region) != borrowRef) {
            errorMsgNode((INode*)var, ErrorTypeVariant,
                "A reference into a managed value (an Rc, a Uni) cannot lend the contents of %s as a binding yet: match a borrow of the value, '&', or the value itself.",
                &variant->namesym->namestr);
            var->vtype = errorType;
            var->value = NULL;
            return 1;
        }
        // A borrow of the contents, as the narrowed reference is of the variant
        RefNode *borrow = newRefNodeFull(BorrowTag, (INode*)var, (INode*)borrowRef, newPermUseNode((PermNode*)itypeGetTypeDcl(ref->perm)), contents);
        var->value = (INode*)borrow;
    }
    else
        var->value = contents;
    varDclHoistBefore(pstate, var, alias);
    return 1;
}

// Type check cast node:
// - reinterpret cast types must be same size
// - a struct, an enum or a char target takes only a coercion (castRecastTargetCheck)
// - a bound pattern's conversion narrows a reference, or a value of a sum type
void castTypeCheck(TypeCheckState *pstate, CastNode *node) {
    // A bound pattern's conversion castBindProject has checked
    if (node->flags & FlagMatchChecked)
        return;
    if (iexpTypeCheckAny(pstate, &node->exp) == 0)
        return;
    // A bound pattern's conversion binds its pattern as the 'is' test before it
    // did. If that names nothing, the test has said so, and the variable this
    // conversion initializes takes the error type from it and says nothing more.
    if ((node->flags & FlagMatchBind) && !castPatternBind(node, 0)) {
        node->vtype = errorType;
        return;
    }
    if (itypeTypeCheck(pstate, &node->typ) == 0)
        return;

    node->vtype = node->typ;
    if ((node->flags & FlagMatchBind) && castTraitBind(node))
        return;
    // 'null as *T' is the null of the pointer type named; 'as' anything else
    // asks a pointer to be what it is not
    if (litAdoptNullType(&node->exp, node->typ) && inodeIsError(node->exp)) {
        node->vtype = errorType;
        return;
    }
    INode *fromtype = iexpGetTypeDcl(node->exp);
    INode *totype = itypeGetTypeDcl(node->vtype);

    // A slice 'as' a pointer to its elements is the address of the first, the
    // count dropped. It is no reinterpretation (a slice is two words), so it is
    // the conversion the old implicit coercion made, asked for. Only the
    // pointer of the slice's own element type: it is no way to retype memory.
    if (!(node->flags & FlagConvert) && fromtype->tag == ArrayRefTag && totype->tag == PtrTag
        && itypeIsSame(((RefNode*)fromtype)->vtexp, ((StarNode*)totype)->vtexp)) {
        node->flags |= FlagConvert;
        return;
    }

    // A reference 'as' a virtual reference is the conversion a call argument gets
    // (safe-types.html, "Where an expression needs a coercion said out loud"): it
    // attaches the struct's table of methods, so it is no reinterpretation
    if (!(node->flags & FlagConvert) && fromtype->tag == RefTag && totype->tag == VirtRefTag) {
        if (!iexpCoerceIn(pstate, &node->exp, node->typ)) {
            // The refusal a call argument gets (fnCallTypeCheck)
            char why[400];
            if (structPrivateRefWhy(why, sizeof(why), fromtype, totype))
                errorMsgNode(node->exp, ErrorPrivateMatch, "Expression's type does not match the virtual reference wanted.%s", why);
            else if (structDefaultRefWhy(why, sizeof(why), fromtype, totype))
                errorMsgNode(node->exp, ErrorInvType, "Expression's type does not match the virtual reference wanted.%s", why);
            else
                errorMsgNode(node->exp, ErrorInvType, "Expression's type does not match the virtual reference wanted.");
        }
        return;
    }

    // Handle reinterpret casts, which must be same size
    if (!(node->flags & FlagConvert)) {
        if (castRecastTargetCheck(node, fromtype, totype))
            return;
        if (castRefPermCheck(node, fromtype, totype))
            return;
        if (castRefRegionCheck(node, fromtype, totype))
            return;
        // usize and isize are as wide as a pointer, which a fixed-width number
        // is only on some targets, so no reinterpretation joins the two: what
        // compiles on x64 must compile on wasm32
        int errsbefore = errors;
        if (isNbr(fromtype) && isNbr(totype)
            && castPtrSizedNbr(fromtype) != castPtrSizedNbr(totype))
            errorMsgNode(node->exp, ErrorPtrSizedAs,
                "usize and isize are pointer-sized, so 'as' may not reinterpret one as a fixed-width number, or a fixed-width number as one; convert with usize.from(x) or u64.from(x)");
        else if (totype->tag != StructTag) {
            uint32_t tosize = castBitsize(totype);
            if (tosize == 0 || tosize != castBitsize(fromtype))
                errorMsgNode(node->exp, ErrorInvType, "May only reinterpret value to the same sized primitive type");
        }
        // A key's brand is neither lost nor gained by a cast, but through a
        // raw pointer, which nothing checks: so a region makes its keys, '(p as
        // *T) as &'=a mut T', from the memory it hands out
        if (lifeInvariantSeen && lifeBrandKnown(node->typ, node->typ)
            && totype->tag != PtrTag && fromtype->tag != PtrTag)
            lifeBrandsCoerce(((IExpNode*)node->exp)->vtype, node->typ, node->exp);
        // Last, so a cast already refused (a brand lost among them) says so alone
        if (errors == errsbefore)
            castRefViewCheck(node, fromtype, totype);
        return;
    }

    // A pattern's type names the brands the matched value carries, and no others:
    // 'case let Some[&'=a T](s)' rebrands nothing
    if (lifeInvariantSeen && lifeBrandKnown(node->typ, node->typ))
        lifeBrandsCoerce(((IExpNode*)node->exp)->vtype, node->typ, node->typ);

    // A conversion checked here is a bound pattern's: no operator builds one,
    // and one a coercion injects is built already typed. A reference narrowed
    // to a reference is a bitcast after all, and one narrowed from a sum type
    // must be one nothing can change the variant under while it is used.
    if (fromtype->tag == RefTag && totype->tag == RefTag) {
        node->flags &= 0xFFFF - FlagConvert;
        castSumInterior(node, (RefNode *)fromtype, (RefNode *)totype);
        return;
    }
    // A virtual reference narrows to the reference it was made from, and a
    // value of a sum type, a struct carrying SameSize, to its variant
    if (totype->tag == RefTag && fromtype->tag == VirtRefTag)
        return;
    if (totype->tag == StructTag && fromtype->tag == StructTag && (fromtype->flags & SameSize))
        return;
    // Anything else is usually a pattern its 'is' test, checked first, has
    // refused already
    errorMsgNode(node->vtype, ErrorInvType, "Unsupported built-in type conversion");
}

// Analyze type comparison (is) node.
// This only supports whether downcasting specialization is possible
void castIsTypeCheck(TypeCheckState *pstate, CastNode *node) {
    node->vtype = (INode*)boolType;
    // Not iexpTypeCheckAny: a left side that is no expression is refused below,
    // once, with this test's own message
    inodeTypeCheckAny(pstate, &node->exp);
    narrowNoteTest((INode*)node);
    // A value already reported has no variants to name, so the pattern says nothing of it
    if (isExpNode(node->exp) && ((IExpNode*)node->exp)->vtype == errorType) {
        NameUseNode *root = castPatternName(node->typ, NULL);
        if (root) {
            root->flags &= 0xFFFF - FlagPattern;
            root->dclnode = errorType;
        }
        return;
    }
    if (!castPatternBind(node, 1))
        return;
    itypeTypeCheck(pstate, &node->typ);
    if (!isExpNode(node->exp)) {
        errorMsgNode(node->exp, ErrorInvType, "'is' requires a typed expression to the left");
        return;
    }
    if (!isTypeNode(node->typ)) {
        errorMsgNode(node->typ, ErrorInvType, "'is' requires a type to the right");
        return;
    }

    // A 'unionc' records no member, so no test can ask which it holds
    INode *subjtype = iexpGetTypeDcl(node->exp);
    if (subjtype->tag == RefTag)
        subjtype = itypeGetTypeDcl(((RefNode*)subjtype)->vtexp);
    if (subjtype->tag == StructTag && ((StructNode*)subjtype)->isunionc) {
        errorMsgNode((INode*)node, ErrorUnioncUse,
            "'%s' is a 'unionc', a C-style union: it records no member, so 'is' and 'match' cannot ask which it holds.",
            &((StructNode*)subjtype)->namesym->namestr);
        return;
    }

    // A trait named on an enum matches the variants that comply
    if (castTraitIsCheck(node))
        return;

    // Downcasting type check from a virt ref to a ref, or from a ref to a ref?
    INode *totype = itypeGetTypeDcl(node->typ);
    INode *fromtype = iexpGetTypeDcl(node->exp);
    if (totype->tag == RefTag && (fromtype->tag == VirtRefTag || fromtype->tag == RefTag)) {
        RefNode *from = (RefNode*)fromtype;
        RefNode *to = (RefNode*)totype;

        // Regions must match. A downcast may not move a reference from one region
        // to another: they are represented differently in memory, so there is no
        // recast between them, not even into a borrow.
        TypeCompare result = itypeIsSame(from->region, to->region) ? EqMatch : NoMatch;
        if (result != NoMatch)
            result = permMatches(to->perm, from->perm);
        if (result == NoMatch) {
            errorMsgNode((INode*)node, ErrorInvType, "Reference region/permission won't downcast safely this way");
            return;
        }
        // A '&imm' or '&uni' pattern lends from the matched '&uni', which one held
        // where others reach it does not
        if (borrowUniSharedRefused(node->exp, to->perm)
            || borrowUniReadPathRefused(node->exp, to->perm))
            return;

        // Under the refs should be a structure. Be sure to is a subtype of from
        // Note that region/permission downcast covariantly, but the structure is contravariant
        StructNode *fromstr = (StructNode*)itypeGetTypeDcl(((RefNode*)fromtype)->vtexp);
        StructNode *tostr = (StructNode*)itypeGetTypeDcl(((RefNode*)totype)->vtexp);
        // Only a struct meets a trait, so a value seen through one is never anything else
        if (from->tag == VirtRefTag && fromstr->tag == StructTag && tostr->tag != StructTag
            && !(fromstr->flags & HasTagField)) {
            errorMsgNode((INode*)node, ErrorInvType,
                "%s does not meet %s, so no value seen through %s is one: only a type that meets the trait can be narrowed to.",
                itypeName((INode*)tostr), &fromstr->namesym->namestr, &fromstr->namesym->namestr);
            return;
        }
        if (fromstr->tag == StructTag && tostr->tag == StructTag) {
            if (from->tag == VirtRefTag) {
                // A virtual reference to an open trait was made from a concrete
                // type, and its vtable pointer says which. A trait or an enum is
                // no such type: no vtable is ever built for one, only for its
                // implementers or variants, so there is nothing to compare with.
                if ((tostr->flags & TraitType) && !(fromstr->flags & HasTagField)) {
                    if (tostr->flags & EnumType)
                        errorMsgNode((INode*)node, ErrorInvType,
                            "%s is a trait or enum, and a virtual reference narrows only to the concrete type it was made from. Narrow to one of its variants or implementers.",
                            &tostr->namesym->namestr);
                    else
                        errorMsgNode((INode*)node, ErrorPatTrait,
                            "%s is a trait, and a virtual reference narrows only to the concrete type it was made from. A trait pattern is for an enum, which can say which of its variants comply with it; narrow this to one of its implementers.",
                            &tostr->namesym->namestr);
                    return;
                }
                if (structVirtRefMatches(fromstr, tostr))
                    return;
                // A type that does not meet the trait is never what a virtual
                // reference to it was made from: there is no tag to miss
                if (!(fromstr->flags & HasTagField)) {
                    errorMsgNode((INode*)node, ErrorInvType,
                        "%s does not meet %s, so no value seen through %s is one: only a type that meets the trait can be narrowed to.",
                        &tostr->namesym->namestr, &fromstr->namesym->namestr, &fromstr->namesym->namestr);
                    return;
                }
            }
            // Downcasting tagged ref-to-trait to ref-to-struct requires tag
            if (!(fromstr->flags & HasTagField)) {
                errorMsgNode((INode*)node, ErrorInvType, "Impossible to downcast without a tag");
                return;
            }
            // Narrowing to the type the value already has is no downcast, and
            // structMatches is only for two different types: it falls through
            // to the "already narrowed" diagnostic below
            if (fromstr != tostr && structMatches(fromstr, (INode*)tostr, Regref))
                return;
        }
    }

    // Downcasting type check from a tagged trait to a subtype struct
    else if (fromtype->tag == StructTag && totype->tag == StructTag) {
        StructNode *from = (StructNode*)fromtype;
        if (!(from->flags & HasTagField)) {
            errorMsgNode((INode*)node, ErrorInvType, "Impossible to downcast without a tag");
            return;
        }
        if ((INode*)from != totype && structMatches(from, totype, Coercion))
            return;
    }

    // Narrowing something already concrete, which is a different mistake from
    // naming two incompatible types and deserves to be told apart from it. The
    // usual way in is not a downcast the author wrote: a method with a body
    // declared on a union or closed trait is a *default*, cloned into every
    // variant with 'Self' repointed, so inside it 'self' is one variant and
    // 'match self' asks to narrow a type that is already as narrow as it gets.
    // Reporting only that the types do not match sends the reader to look at the
    // pattern, where nothing is wrong.
    INode *fromstrnode = (fromtype->tag == RefTag || fromtype->tag == VirtRefTag)
        ? itypeGetTypeDcl(((RefNode*)fromtype)->vtexp) : fromtype;
    if (fromstrnode->tag == StructTag && !(fromstrnode->flags & TraitType)) {
        StructNode *fromstr = (StructNode*)fromstrnode;
        StructNode *base = structBaseTraitDcl(fromstr);
        if (base == NULL)
            errorMsgNode((INode*)node, ErrorInvType,
                "%s is a concrete type, so there is nothing to narrow.",
                &fromstr->namesym->namestr);
        else if (node->instnode)
            // Cloned from somewhere, which is what a default method's copy is
            errorMsgNode((INode*)node, ErrorInvType,
                "%s is one variant of %s, so it is already narrowed. A method with a body is copied into each variant, and `self` is that variant inside the copy. Declare the method without a body and implement it in each variant.",
                &fromstr->namesym->namestr, &base->namesym->namestr);
        else
            errorMsgNode((INode*)node, ErrorInvType,
                "%s is one variant of %s, so it is already narrowed. Only a reference to %s narrows to a variant.",
                &fromstr->namesym->namestr, &base->namesym->namestr, &base->namesym->namestr);
        return;
    }

    StructNode *pattrait = castPatternTrait(node->typ);
    if (pattrait != NULL)
        errorMsgNode((INode*)node, ErrorPatTrait,
            "%s is a trait, and only an enum can say which of its values comply with a trait. Match an enum, or narrow this value to a concrete type.",
            &pattrait->namesym->namestr);
    else
        errorMsgNode((INode*)node, ErrorInvType, "Types are not compatible for this downcast specialization");
}
