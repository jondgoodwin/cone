/** Expression nodes that return a typed value
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "ir.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>

// Return expression node's "declared" type
INode *iexpGetTypeDcl(INode *node) {
    if (isExpNode(node) || (node)->tag == VarDclTag || (node)->tag == FnDclTag || (node)->tag == FieldDclTag) {
        return itypeGetTypeDcl(((IExpNode *)node)->vtype);
    }
    else {
        //if (isTypeNode(node)) // caller should be using itypeGetTypeDcl()
        //    return node;
        errorUnreachable(node, "a request for the type of a node that is not an expression");
        return unknownType;
    }
}

// Return type (or de-referenced type if ptr/ref)
INode *iexpGetDerefTypeDcl(INode *node) {
    return itypeGetDerefTypeDcl(iexpGetTypeDcl(node));
}

// Report (ErrorNotTyped) that 'node', not an expression, stands where one is wanted.
// A type used as a value is named in the message.
void iexpNotTypedMsg(INode *node) {
    if (isTypeNode(node) || (isNameUseNode(node) && nameUseGroup((NameUseNode*)node) == TypeGroup)) {
        char spelled[160];
        spelled[0] = '\0';
        itypeSpellCat(spelled, sizeof(spelled), node, 0);
        if (spelled[0]) {
            errorMsgNode(node, ErrorNotTyped,
                "Expected a typed expression, but `%s` is a type, not a value: a type's name stands for no value, so write a value of it, or call one of its functions.",
                spelled);
            return;
        }
    }
    errorMsgNode(node, ErrorNotTyped, "Expected a typed expression.");
}

// Type check node we expect to be an expression. Return 0 if not.
int iexpTypeCheckAny(TypeCheckState *pstate, INode **from) {
    inodeTypeCheckAny(pstate, from);
    // From should be a typed expression node
    if (!isExpNode(*from)) {
        iexpNotTypedMsg(*from);
        return 0;
    }
    return 1;
}

// Set only around the coercion of a condition operand (iexpCoerceCondition).
// A value of any type with isTrue (a number, Option, Result, a user type) converts to
// bool through it there and under '!', and nowhere else. In particular not as an
// operand of '||' or '&&' (their operands are checked outside the window; an Option
// or Result on a bool's right is refused by logicTypeCheck with its own message, since
// those operators are methods of Option and Result). Elsewhere ('let b: bool = x', an
// argument, a return) it is refused: ErrorTruthOutsideCondition, from iexpCoerce.
static int iexpInCondition = 0;

// Set while a local's initializer is coerced to its declared type (iexpTypeCheckCoerceLocal)
static int iexpCopyMutOut = 0;

// The check state under way where a coercion is asked for with one (iexpCoerceIn,
// iexpCoerceCondition), which the isTrue a coercion to bool injects is lowered with: it
// lends a temporary receiver (a returned Option) for the statement being checked
static TypeCheckState *iexpCoerceState = NULL;

// Is the expression's type Option or Result, or a variant of one?
int iexpIsOptionOrResult(INode *node) {
    if (!isExpNode(node))
        return 0;
    INode *type = iexpGetDerefTypeDcl(node);
    StructNode *enumdcl = structVariantEnum(type);
    if (enumdcl == NULL && type != NULL && type->tag == StructTag)
        enumdcl = (StructNode*)type;
    return enumdcl != NULL && (enumdcl->namesym == optionName || enumdcl->namesym == resultName);
}

// Coerce a condition's operand to bool: the one place, with '!', where an
// Option or Result converts to it
int iexpCoerceCondition(TypeCheckState *pstate, INode **from) {
    int saved = iexpInCondition;
    iexpInCondition = 1;
    int ok = iexpCoerceIn(pstate, from, (INode*)boolType);
    iexpInCondition = saved;
    return ok;
}

// iexpTypeCheckCoerce to bool for the operand of '!'; the check is outside the
// window, so a condition nested in the operand is judged on its own
int iexpTypeCheckCoerceCondition(TypeCheckState *pstate, INode **from) {
    inodeTypeCheck(pstate, from, (INode*)boolType);
    int saved = iexpInCondition;
    iexpInCondition = 1;
    int ok = iexpCheckedCoerceIn(pstate, (INode*)boolType, from);
    iexpInCondition = saved;
    return ok;
}

// ---- A plain value into an Option (Jon, Question 20, 23 Nov 2026): a value of type T converts to
// 'Option[T]' as 'Some(value)', one level only ('??i32' takes 'Some(5)', never 5). Never into a Result.
// An overload choice first asks with the wrap off (iexpOptWrapOff) and allows it only when no candidate
// takes the call as written; a macro's lazy parameter never takes it (that argument is substituted as
// written, so a wrap there would fail inside the macro's body).
int iexpOptWrapOff = 0;
static int iexpOptWrapBusy = 0;
// Does this value reach an Option only by being what its 'Some' holds? Answers the variant and its payload
static int iexpOptWrapApplies(INode **from, INode *totypedcl, StructNode **variant, INode **payload) {
    if (iexpOptWrapOff || iexpOptWrapBusy || !isExpNode(*from) || totypedcl == NULL)
        return 0;
    StructNode *v = propagateOptionSome(totypedcl);
    if (v == NULL)
        return 0;
    INode *held = propagateSuccessHeld(v);
    if (held == NULL)
        return 0;
    INode *fromtype = iexpGetTypeDcl(*from);
    if (fromtype == errorType || fromtype == unknownType)
        return 0;
    iexpOptWrapBusy = 1;
    int direct = iexpMatches(from, totypedcl, Coercion) != NoMatch;
    int viaheld = !direct && iexpMatches(from, held, Coercion) != NoMatch;
    iexpOptWrapBusy = 0;
    if (!viaheld)
        return 0;
    *variant = v;
    *payload = held;
    return 1;
}
static int iexpOptWrapMake(INode **from, INode *totype, StructNode *variant, INode *payload) {
    TypeCheckState *pstate = iexpCoerceState ? iexpCoerceState : inodeCheckState;
    if (pstate == NULL)
        return 0;
    if (!iexpCoerce(from, payload))
        return 0;
    INode *call = propagateWrap(variant, *from, *from);
    INode *checkedwas = inodeCheckedOnce;
    inodeCheckedOnce = *from;       // the value is checked: an operator's call is not checked twice
    inodeTypeCheck(pstate, &call, totype);
    inodeCheckedOnce = checkedwas;
    *from = call;
    return iexpCoerce(from, totype);
}

// Does the type declare an isTrue a condition can test it through? A value of a variant
// reaches its enum's isTrue that takes the whole enum ('self: &Option[T]'), as it
// reaches any such method (fnCallLowerMethod)
static int iexpHasIsTrue(INode *fromtype) {
    INode *foundnode = aliasDclResolve(iTypeFindFnField(fromtype, istrueName));
    StructNode *enumdcl;
    if (foundnode == NULL && (enumdcl = structVariantEnum(fromtype)) != NULL)
        foundnode = aliasDclResolve(iNsTypeFindFnField((INsTypeNode*)enumdcl, istrueName));
    return foundnode && (foundnode->tag == FnDclTag || foundnode->tag == FnOverloadDclTag);
}

// Return whether it is okay for from expression to be coerced to to-type
TypeCompare iexpMatches(INode **from, INode *totype, SubtypeConstraint constraint) {
    // A 'null' not yet typed is whichever raw pointer type is wanted, and nothing else
    if (litIsUntypedNull(*from))
        return litNullMatches(*from, totype) ? EqMatch : NoMatch;

    INode *fromtype = iexpGetTypeDcl(*from);

    // Is totype a supertype of (or equivalent to) from's type?
    TypeCompare result = itypeMatches(totype, fromtype, constraint);
    if (result != NoMatch)
        return result;

    // An actor's handle where an actor trait's handle is wanted is converted by
    // the language (actorTraitCoerce), which judges whether the actor conforms
    if (actorTraitWanted(fromtype, itypeGetTypeDcl(totype)))
        return ConvByMeth;

    // Handle implicit coercion to boolean, if type supports "isTrue" method, and only in a
    // condition. Elsewhere a bool wanted is refused for every type (iexpCoerce says why)
    if (totype == (INode*)boolType) {
        if (!iexpInCondition)
            return NoMatch;
        return iexpHasIsTrue(fromtype) ? ConvByMeth : NoMatch;
    }

    // Handle implicit conversion of untyped literal integer to any number type
    INode *totyp = itypeGetTypeDcl(totype);
    if ((*from)->tag == ULitTag && ((*from)->flags & FlagUnkType) && totyp != (INode*)charType
        && (totyp->tag == UintNbrTag || totyp->tag == IntNbrTag || totyp->tag == FloatNbrTag)) {
        return ConvSubtype;  // For literals, we do not care if to a supertype (for user convenience)
    }
    // An untyped float literal likewise stands for any float type, f32 included
    if ((*from)->tag == FLitTag && ((*from)->flags & FlagUnkType) && totyp->tag == FloatNbrTag)
        return ConvSubtype;

    // An ASCII character literal, as written, stands for a u8 where one is wanted
    if (litCharMatchesByte(*from, totyp))
        return ConvSubtype;

    // A string literal fills a byte array of its length, and is copied into an
    // owner of 'str'
    if (slitMatches(*from, totyp))
        return ConvSubtype;

    // A string literal is lent as a temporary where a read-only borrow of a
    // type that declares 'fromLiteral' is wanted, in a call that no candidate
    // takes without it (slitBorrowFallback); iexpCoerceIn makes the borrow
    if (slitBorrowOffered(*from, totyp))
        return ConvSubtype;

    // Can we auto-borrow to match on the expected type?
    if (borrowAutoMatches(*from, (RefNode*)totyp)) {
        return ConvBorrow;    // Auto-borrow
    }

    {
        StructNode *wv; INode *wp;
        if (constraint == Coercion && iexpOptWrapApplies(from, totyp, &wv, &wp)) {
            return ConvSubtype;
        }
    }
    return NoMatch;
}

INode *iexpMutDclEnum(INode *perm, INode **valuep) {
    if (perm == NULL || itypeGetTypeDcl(perm) != (INode*)mutPerm || !isExpNode(*valuep))
        return NULL;
    INode *vtype = ((IExpNode*)*valuep)->vtype;
    StructNode *enumdcl = structVariantEnum(itypeGetTypeDcl(vtype));
    if (enumdcl == NULL)
        return NULL;
    // The enum of a generic's variant is the instance the initializer fixes ('Some(5)'
    // is an 'Option[i32]'); a variant whose type arguments nothing fixed ('None') is of
    // the generic itself, and keeps the variant's type
    if (enumdcl->genericinfo != NULL)
        return NULL;
    // An '@unsized' enum has no size to hold a variant at, and a variant that does
    // not coerce to it keeps its own type
    INode *nosizeroot;
    if (itypeNoSizeCause((INode*)enumdcl, &nosizeroot) != NULL
        || itypeMatches((INode*)enumdcl, vtype, Coercion) == NoMatch)
        return NULL;
    if (!iexpCoerce(valuep, (INode*)enumdcl))
        return NULL;
    return (INode*)enumdcl;
}

// Is this the type of a borrowed reference, whose scope is a lifetime? A key's
// invariant lifetime is no scope: it goes anywhere. A reference to a function has
// no scope: it is global (iexpIsFnRef).
int iexpIsBorrowType(INode *type) {
    return (type->tag == RefTag || type->tag == ArrayRefTag || type->tag == VirtRefTag)
        && ((RefNode*)type)->region == borrowRef && !lifeIsInvariant(((RefNode*)type)->lifename)
        && !iexpIsFnRef(type);
}

// Is this the type of a reference to a function ('&fn(...)', not a closure's '&<fn')?
// What it refers to is a function of a compiled program, which exists for the whole
// program, so the reference has the global lifetime wherever it came from: a
// parameter, a local, a field, a call's result (Jon, 19 Nov 2026; design-principles
// section 7). Code made at run time and later freed would not have that, and will
// need a lifetime when Cone can express one.
int iexpIsFnRef(INode *type) {
    return type->tag == RefTag && ((RefNode*)type)->region == borrowRef && ((RefNode*)type)->vtexp
        && isTypeNode(((RefNode*)type)->vtexp) && itypeGetTypeDcl(((RefNode*)type)->vtexp)->tag == FnSigTag;
}

// A copy of the borrowed-reference type 'typedcl' carrying the lifetime 'scope'.
// A declared type is one node shared by everything written with it, so a
// lifetime known only where the type is used goes on a copy belonging to that
// use -- exactly as fnCallFinalizeArgs builds one for a call's result.
INode *iexpScopedBorrowType(INode *typedcl, INode *lexnode, uint16_t scope) {
    RefNode *ref = (RefNode*)typedcl;
    RefNode *scoped = newRefNodeFull(typedcl->tag, lexnode, borrowRef, ref->perm, ref->vtexp);
    scoped->scope = scope;
    scoped->lifename = ref->lifename;
    scoped->bound = ref->bound;
    scoped->marks = ref->marks;
    return (INode*)scoped;
}

// The type of a value that may be any of several -- an 'if' or 'match' arm, a
// block's last value or one of its breaks -- given 'scope', the narrowest
// lifetime among them (the highest number). Whichever value is given, it lives
// only as long as the shortest-lived could, so a borrowed-reference type carries
// that lifetime.
INode *iexpNarrowestType(INode *type, INode *lexnode, uint16_t scope) {
    INode *typedcl = itypeGetTypeDcl(type);
    if (!iexpIsBorrowType(typedcl) || scope <= ((RefNode*)typedcl)->scope)
        return type;
    return iexpScopedBorrowType(typedcl, lexnode, scope);
}

// Widen 'scope', the narrowest lifetime seen so far, by the value 'exp'
uint16_t iexpNarrowerScope(uint16_t scope, INode *exp) {
    if (!isExpNode(exp))
        return scope;
    INode *type = iexpGetTypeDcl(exp);
    if (iexpIsBorrowType(type) && ((RefNode*)type)->scope > scope)
        return ((RefNode*)type)->scope;
    return scope;
}

// The type a coercion's result carries. A borrowed reference keeps the lifetime
// it was borrowed with when it is widened to a base trait's reference or turned
// into a virtual reference: the value still points at what it was borrowed from.
// An owning reference held in a place and wanted as a borrowed one is borrowed
// from ('&*owner'), so the result has the lifetime of a borrow through the
// owner: the place's, a by-value parameter's or a local's never reaching the
// caller. The type coerced to is a declared node, so the scope goes on a copy
// belonging to this coercion. varDclTypeCheck gives a local declared with a
// borrowed-reference type the same copy, so the local keeps its initializer's
// lifetime.
INode *iexpCoerceType(INode *from, INode *totypedcl) {
    if (!iexpIsBorrowType(totypedcl))
        return totypedcl;
    INode *fromtype = iexpGetTypeDcl(from);
    uint16_t scope = 0;
    if (iexpIsBorrowType(fromtype))
        scope = ((RefNode*)fromtype)->scope;
    else if ((fromtype->tag == RefTag || fromtype->tag == VirtRefTag) && iexpIsLval(from)) {
        INode *lvalperm = (INode*)immPerm;
        iexpGetLvalInfo(from, &lvalperm, &scope);
    }
    if (scope == 0)
        return totypedcl;
    return iexpScopedBorrowType(totypedcl, from, scope);
}

static int iexpCoerceShape(INode **from, INode *totype);

// Is this a reference to text: '&str', which a literal is?
static int iexpIsTextRef(INode *type) {
    return type->tag == RefTag && itypeGetTypeDcl(((RefNode*)type)->vtexp) == (INode*)strTypeDcl;
}

// Refuse, saying what is meant, a crossing between a slice, text, a raw
// pointer and a 'cstr' that the C boundary asks to be explicit. Answers 1
// having reported it. The caller builds the conversion anyway, so what uses the
// value says nothing more.
static int iexpCPtrMismatch(INode *from, INode *totypedcl) {
    INode *fromtype = iexpGetTypeDcl(from);
    int toptr = totypedcl->tag == PtrTag;
    int tocstr = totypedcl == (INode*)cstrTypeDcl;
    if (toptr && fromtype->tag == ArrayRefTag
        && itypeIsSame(((RefNode*)fromtype)->vtexp, ((StarNode*)totypedcl)->vtexp)) {
        errorMsgNode(from, ErrorCPtrConv,
            "A slice is an address and a count, not a pointer. Take its address explicitly, 'xs as *%s'; a C function that takes a string is declared with 'cstr'.",
            itypeName(((StarNode*)totypedcl)->vtexp));
        return 1;
    }
    if (toptr && iexpIsTextRef(fromtype)) {
        errorMsgNode(from, ErrorCPtrConv,
            "Text is not a pointer. A C function that takes a string is declared with 'cstr', which a literal or a String's 'cstr()' is; for the bytes alone, 's as &Array[u8]' and then 'as *u8'.");
        return 1;
    }
    if (toptr && fromtype == (INode*)cstrTypeDcl) {
        errorMsgNode(from, ErrorCPtrConv,
            "A cstr is not a raw pointer. Its pointer is 'c.ptr()'.");
        return 1;
    }
    if (tocstr && fromtype->tag == PtrTag) {
        errorMsgNode(from, ErrorCPtrConv,
            "A raw pointer is no cstr, which promises a NUL after its bytes. 'cstr.fromPtr(p)' says that this pointer's bytes end in one.");
        return 1;
    }
    if (tocstr && (iexpIsTextRef(fromtype) || fromtype->tag == ArrayRefTag)) {
        errorMsgNode(from, ErrorCPtrConv,
            "Text or a slice promises no NUL after its bytes, so it is no cstr. A literal is one, and so is a String's 'cstr()': 'String.from(s).cstr()' copies this.");
        return 1;
    }
    return 0;
}

int iexpCharNumberMismatch(INode *from, INode *totypedcl) {
    INode *fromtype = iexpGetTypeDcl(from);
    // A number here is any but bool, which has its own message, and char
    int tonumber = isNbr(totypedcl) && totypedcl != (INode*)boolType && totypedcl != (INode*)charType;
    int fromnumber = isNbr(fromtype) && fromtype != (INode*)boolType && fromtype != (INode*)charType;
    if (litCharRefusedAsByte(from, totypedcl)) {
        errorMsgNode(from, ErrorCharNotNbr,
            "This character literal is U+%04" PRIX64 ", beyond ASCII, so it is no u8: a byte of its UTF-8 is not the code point. It is a char; convert it explicitly, 'u8.from(c)', for its low 8 bits, or write its bytes in a string.",
            (uint64_t)((ULitNode*)from)->uintlit);
        return 1;
    }
    if (fromtype == (INode*)charType && tonumber) {
        errorMsgNode(from, ErrorCharNotNbr,
            "A char is not a number, and %s is wanted here. Convert it explicitly, '%s.from(c)'.",
            itypeName(totypedcl), itypeName(totypedcl));
        return 1;
    }
    if (totypedcl == (INode*)charType && fromnumber) {
        errorMsgNode(from, ErrorCharNotNbr,
            "%s is not a char, and a char is wanted here. Convert it explicitly, 'char.from(n)'.",
            itypeName(fromtype));
        return 1;
    }
    return 0;
}

// Coerce from-node's type to 'to' expected type, if needed
// Return 1 if type "matches", 0 otherwise. A value meeting a type also meets
// its invariant lifetimes, which must be the same brands (lifeBrandsCoerce):
// so a key never reaches where another arena's is wanted, nor loses its brand.
int iexpCoerce(INode **from, INode *totype) {
    INode *fromtype = isExpNode(*from) ? ((IExpNode *)*from)->vtype : NULL;
    INode *at = *from;
    if (!iexpCoerceShape(from, totype))
        return 0;
    // A brand mismatch is reported there; the shape matching keeps the errors
    // from multiplying
    if (lifeInvariantSeen && fromtype)
        lifeBrandsCoerce(fromtype, totype, at);
    return 1;
}

// Coerce an expression to the type its branches or elements met at, which was
// found because each converts to it. A failure is the meet naming a type an arm
// cannot reach, so it is an internal error and never silent. Where an error is
// already reported, an arm's failure may be that one's echo and is left to it.
void iexpCoerceToMeet(INode **from, INode *totype) {
    int before = errors;
    if (iexpCoerce(from, totype) || before > 0 || errors > 0)
        return;
    errorExit(ExitError, "Internal error: a value met its branches' common type but does not convert to it");
}

static int iexpCoerceShape(INode **from, INode *totype) {
    // From should be a typed expression node
    if (!isExpNode(*from)) {
        errorMsgNode(*from, ErrorInvType, "An expression value is expected here.");
        return 0;
    }
    IExpNode *fromnode = (IExpNode *)*from;

    // A 'null' takes the raw pointer type it is wanted as, and is refused
    // wanted as anything else, or as nothing in particular
    if (litAdoptNullType(from, totype))
        return 1;

    // No need to do coercion, if no expected type
    if (totype == unknownType || totype == noCareType)
        return 1;

    INode *totypedcl = itypeGetTypeDcl(totype);

    // An untyped integer literal still on its i32 default -- an argument to an
    // overload set, a generic or an operator is type checked before its callee
    // is chosen, so litTypeCheck had no expected type to give it -- takes the
    // number type it is wanted as rather
    // than being converted to it, which would build the constant at 32 bits
    // first. bool is refused by litAdoptNumberType itself, so a literal meets it
    // as any number does, through isTrue.
    if (litAdoptNumberType(from, totypedcl))
        return 1;

    // An ASCII character literal, as written, wanted as a u8 is that byte
    if (litAdoptCharAsByte(from, totypedcl))
        return 1;

    // A string literal fills a byte array of its length, or is copied into an
    // owner of 'str'
    if (slitCoerce(from, totypedcl))
        return 1;

    // A string literal lent as a temporary is made by iexpCoerceIn, which has
    // the type check state its borrow needs. Reached without it, it is not met.
    if (slitBorrowMatches(*from, totypedcl))
        return 0;

    // Are types equivalent, or is 'to' a subtype of fromtypedcl?
    switch (iexpMatches(from, totypedcl, Coercion)) {
    case NoMatch:
        // An array literal is typed from its elements, so it may still reach
        // the wanted array type by coercing each element to its element type
        if ((*from)->tag == ArrayLitTag)
            return arrayLitCoerce((ArrayNode*)*from, totypedcl);
        // So may a value tuple, each value to its element's type
        if ((*from)->tag == VTupleTag)
            return vtupleCoerce((TupleNode*)*from, totypedcl);
        // So may a borrowed constant one, and the borrow then match as it is
        if (borrowConstLitCoerce(*from, totypedcl))
            return iexpMatches(from, totypedcl, Coercion) != NoMatch && iexpCoerce(from, totype);
        // A bool wanted where the value's type has isTrue is refused outside a condition,
        // for every type, and the conversion built anyway so nothing more is said of it
        if (totypedcl == (INode*)boolType && !iexpInCondition && isExpNode(*from)
            && iexpHasIsTrue(iexpGetTypeDcl(*from))) {
            errorMsgNode(*from, ErrorTruthOutsideCondition,
                "%s is not a bool, and a bool is wanted here. A value is tested through its 'isTrue' only in an 'if' or 'while' condition and under '!'. Write 'x.isTrue()' (for a number, 'n != 0').",
                itypeName(iexpGetTypeDcl(*from)));
            INode *conv = (INode*)newConvCastNode(*from, totypedcl);
            inodeLexCopy(conv, *from);
            *from = conv;
            return 1;
        }
        // A bool wanted as a number is refused here, naming the conversion that
        // would say what it means. The conversion is then built anyway, so what
        // uses the value sees the type it wanted and says nothing more.
        if (iexpGetTypeDcl(*from) == (INode*)boolType && isNbr(totypedcl)) {
            errorMsgNode(*from, ErrorBoolNotNbr,
                "A bool is not a number, and %s is wanted here. Convert it explicitly, '%s.from(b)', which gives 0 or 1.",
                itypeName(totypedcl), itypeName(totypedcl));
            INode *conv = (INode*)newConvCastNode(*from, totypedcl);
            inodeLexCopy(conv, *from);
            *from = conv;
            return 1;
        }
        // A char is no number, nor a number a char (a non-ASCII character
        // literal wanted as a u8 included): the conversion is asked for. It is
        // then built anyway, as for a bool, so what uses the value says nothing more.
        if (iexpCharNumberMismatch(*from, totypedcl) || iexpCPtrMismatch(*from, totypedcl)
            || slitBorrowRefused(*from, totypedcl)) {
            INode *conv = (INode*)newConvCastNode(*from, totypedcl);
            inodeLexCopy(conv, *from);
            *from = conv;
            return 1;
        }
        return 0;
    case EqMatch:
        // A '&mut' or '&uni' read out of a place reached through a '&' is a '&',
        // not handed on as the '&mut' it was declared (a held reference's
        // viewpoint adaptation, borrowOwnerLendRefused). A local's typed
        // declaration copies the '&mut' out, as 'let q = *r' does; only '&uni'
        // is refused there. An argument, a self and the like still refuse it.
        if ((totypedcl->tag == RefTag || totypedcl->tag == ArrayRefTag || totypedcl->tag == VirtRefTag)
            && itypeGetTypeDcl(((RefNode*)totypedcl)->region) == (INode*)borrowRef
            && !(iexpCopyMutOut && itypeGetTypeDcl(((RefNode*)totypedcl)->perm) == (INode*)mutPerm))
            borrowOwnerLendRefused(*from, ((RefNode*)totypedcl)->perm);
        // A '&uni' wanted as a borrowed reference, a '&uni' too, is borrowed
        // from (a fresh, shorter loan), not handed over
        if (borrowUniReborrows(*from, totypedcl))
            borrowUniReborrow(from, totypedcl);
        return 1;
    case CastSubtype: {
        // (a '&uni' held where others reach it is not reborrowed on the way
        // through a conversion, so one asking '&uni' or '&imm' is refused here)
        if ((totypedcl->tag == RefTag || totypedcl->tag == ArrayRefTag || totypedcl->tag == VirtRefTag) && ((RefNode*)totypedcl)->region == borrowRef
            && !borrowOwnerLendRefused(*from, ((RefNode*)totypedcl)->perm))
            borrowUniSharedRefused(*from, ((RefNode*)totypedcl)->perm);
        // A '&uni' made a '&' or '&imm' of a supertype ('&imm Base' from a '&uni
        // Enriched') is borrowed from, as when it keeps its type, not copied:
        // nothing else would tie what the cast reference points at to the '&uni',
        // which may be written to (borrowUniReborrowsAcross). One made a '&uni' of
        // the supertype is moved, so no second path to the referent is left.
        if (borrowUniReborrowsAcross(*from, totypedcl)
            && itypeGetTypeDcl(((RefNode*)totypedcl)->perm) != (INode*)uniPerm) {
            borrowUniReborrowAcross(from, totypedcl);
            return iexpCoerce(from, totype);
        }
        // A sole owner wanted as a '&uni' borrowed reference is borrowed from,
        // as it is when wanted as a '&' or '&mut', not moved into the borrow
        if (borrowOwnerLendsUni(*from, totypedcl)) {
            borrowOwnerLend(from, totypedcl);
            return iexpCoerce(from, totype);
        }
        // An enrichment's own 'final' runs only while the value is typed as the
        // enrichment: by value, into its base, it would never run. The recast is
        // built anyway, so what uses the value says nothing more.
        StructNode *skipbase = NULL;
        StructNode *skipped = structEnrichFinalSkipped(iexpGetTypeDcl(*from), totypedcl, &skipbase);
        if (skipped && namespaceFind(&skipbase->namespace, finalName) != NULL)
            errorMsgNode(*from, ErrorEnrichFinalSkipped,
                "%s declares its own 'final', which would be skipped: this hands the value on as %s, which has a different 'final', and the value is then dropped as %s. Keep it typed as %s, or lend it as a '&' reference.",
                itypeName((INode*)skipped), itypeName((INode*)skipbase), itypeName((INode*)skipbase), itypeName((INode*)skipped));
        else if (skipped)
            errorMsgNode(*from, ErrorEnrichFinalSkipped,
                "%s declares its own 'final', which would be skipped: this hands the value on as %s, which has none, and the value is then dropped as %s. Keep it typed as %s, or lend it as a '&' reference.",
                itypeName((INode*)skipped), itypeName((INode*)skipbase), itypeName((INode*)skipbase), itypeName((INode*)skipped));
        INode *newfrom = (INode*)newRecastNode(*from, iexpCoerceType(*from, totypedcl));
        inodeLexCopy(newfrom, *from);
        *from = newfrom;
        return 1;
    }
    case ConvSubtype: {
        {
            StructNode *wv; INode *wp;
            if (iexpOptWrapApplies(from, totypedcl, &wv, &wp))
                return iexpOptWrapMake(from, totype, wv, wp);
        }
        // A virtual reference or slice made from a '&uni' held where others reach
        // it is the same, as a conversion above
        if ((totypedcl->tag == RefTag || totypedcl->tag == ArrayRefTag || totypedcl->tag == VirtRefTag) && ((RefNode*)totypedcl)->region == borrowRef
            && !(totypedcl->tag == VirtRefTag && borrowOwnerLendRefused(*from, ((RefNode*)totypedcl)->perm)))
            borrowUniSharedRefused(*from, ((RefNode*)totypedcl)->perm);
        // A '&uni' made a virtual reference or a slice is borrowed from, as when it
        // keeps its kind, not copied: the virtual reference or slice would otherwise
        // be a second path to the referent with no loan, which a write through the
        // '&uni' frees or changes (borrowUniReborrowsAcross)
        if (borrowUniReborrowsAcross(*from, totypedcl)) {
            borrowUniReborrowAcross(from, totypedcl);
            return iexpCoerce(from, totype);
        }
        // A float literal widened stays a literal, which the positions that
        // require one ask for, and so does a named constant's use
        if (litWidenFloat(from, totypedcl) || litWidenConst(from, totypedcl))
            return 1;
        // Refused in GPU code; the conversion is built anyway, so what uses the
        // value says nothing more
        if (!closureGpuVirtRefused(*from, totypedcl) && flowGpu && totypedcl->tag == VirtRefTag
            && isExpNode(*from) && iexpGetTypeDcl(*from)->tag == RefTag)
            errorMsgNode(*from, ErrorGpuUnavailable,
                "In GPU code a reference to %s cannot be made a virtual reference to %s: it would be called through a table of code pointers, which a GPU has none of. Give the value to a function generic over a trait, '[S Shape]', which is inlined.",
                itypeName(((RefNode*)iexpGetTypeDcl(*from))->vtexp), itypeName(((RefNode*)totypedcl)->vtexp));
        // A plain function made '&<fn(...) + ShapeKeeping' is held to it: the type
        // matched carries only its signature
        if (totypedcl->tag == VirtRefTag && (((RefNode*)totypedcl)->marks & RefMarkShapeKeeping) && isExpNode(*from))
            shapeKeepFnRef(*from, totypedcl);
        INode *newfrom = (INode*)newConvCastNode(*from, iexpCoerceType(*from, totypedcl));
        inodeLexCopy(newfrom, *from);
        *from = newfrom;
        return 1;
    }
    case ConvByMeth:
    {
        if (actorTraitWanted(iexpGetTypeDcl(*from), totypedcl))
            return actorTraitCoerce(iexpCoerceState, from, totype);
        // The injected call takes the operand's position before it is lowered,
        // because lowering is what reports a private or unmatched isTrue
        FnCallNode *istrue = newFnCallLower(*from, *from, 1);
        istrue->methfld = (INode *)newMemberUseNode(istrueName);
        inodeLexCopy(istrue->methfld, *from);
        int success;
        if (iexpGetTypeDcl(*from)->tag == PtrTag)
            success = fnCallLowerPtrMethod(istrue, ptrType);
        else
            success = fnCallLowerMethod(iexpCoerceState, istrue) == 1;
        if (success) {
            *from = (INode*)istrue;
            return 1;
        }
        else
            return 0;
    }
    case ConvBorrow:
    {
        borrowAuto(from, totypedcl);
        return 1;
    }
    default: {
        return 0;
    }
    }
}

// Perform full type check on from-node and ensure it is an expression.
// Then coerce from-node's type to 'to' expected type, if needed
// Return 1 if type "matches", 0 otherwise
int iexpTypeCheckCoerce(TypeCheckState *pstate, INode *totype, INode **from) {
    inodeTypeCheck(pstate, from, totype);
    return iexpCheckedCoerceIn(pstate, totype, from);
}

int iexpTypeCheckCoerceStated(TypeCheckState *pstate, INode *totype, INode **from) {
    INode *saved = genericStatedType;
    genericStatedType = totype;
    int ok = iexpTypeCheckCoerce(pstate, totype, from);
    genericStatedType = saved;
    return ok;
}

int iexpTypeCheckCoerceLocal(TypeCheckState *pstate, INode *totype, INode **from) {
    INode *saved = genericStatedType;
    genericStatedType = totype;
    inodeTypeCheck(pstate, from, totype);
    int savedcopy = iexpCopyMutOut;
    iexpCopyMutOut = 1;
    int ok = iexpCheckedCoerceIn(pstate, totype, from);
    iexpCopyMutOut = savedcopy;
    genericStatedType = saved;
    return ok;
}

// iexpCoerce where the type check state is at hand. A string literal wanted as
// a read-only borrow of a type that declares 'fromLiteral' is lent as a
// temporary of it (slitBorrowCoerce), and that is made only in a function's
// body (scope 2 and up): a temporary lasts to the end of its statement, which a
// global's initializer, a constant, a field's or a parameter's default has no
// statement to give. Anything else is iexpCoerce.
int iexpCoerceIn(TypeCheckState *pstate, INode **from, INode *totype) {
    if (pstate && pstate->scope >= 2 && totype != unknownType && totype != noCareType
        && slitBorrowMatches(*from, itypeGetTypeDcl(totype)))
        return slitBorrowCoerce(pstate, from, totype);
    TypeCheckState *saved = iexpCoerceState;
    iexpCoerceState = pstate;
    int ok = iexpCoerce(from, totype);
    iexpCoerceState = saved;
    return ok;
}

// iexpCoerce for a literal's field value: the check state is lent only to the
// conversion of an actor's handle to an actor trait's (actorTraitCoerce), which
// lends a temporary for an actor made in place. Everything else is iexpCoerce
// as before, so a string literal is not lent as a temporary to a field.
int iexpCoerceActorIn(TypeCheckState *pstate, INode **from, INode *totype) {
    if (isExpNode(*from) && actorTraitWanted(iexpGetTypeDcl(*from), itypeGetTypeDcl(totype)))
        return iexpCoerceIn(pstate, from, totype);
    return iexpCoerce(from, totype);
}

// iexpTypeCheckCoerce for a node already type checked: ensure it is an
// expression, then coerce it to the expected type, if needed
int iexpCheckedCoerceIn(TypeCheckState *pstate, INode *totype, INode **from) {
    if (totype == noCareType)
        return 1;
    if (!isExpNode(*from)) {
        iexpNotTypedMsg(*from);
        return 1; // pretend we match to not provoke additional errors
    }
    return iexpCoerceIn(pstate, from, totype);
}

int iexpCheckedCoerce(INode *totype, INode **from) {
    return iexpCheckedCoerceIn(NULL, totype, from);
}

// Does a plain read-only borrow of 'from' stand where 'to' wants an '&imm' one
// of the same value: the two references, or the same generic type made with one
// each ('Option[&i32]' where 'Option[&imm i32]' is wanted)? Every other argument
// of such a pair must be the same type, so the borrow's permission is the cause.
static int iexpImmBorrowWanted(INode *from, INode *to) {
    INode *fromdcl = itypeGetTypeDcl(from);
    INode *todcl = itypeGetTypeDcl(to);
    // A variant ('Some(&n)') stands for the enum it belongs to
    if (fromdcl->tag == StructTag && ((StructNode*)fromdcl)->basetrait
        && (itypeGetTypeDcl(((StructNode*)fromdcl)->basetrait)->flags & EnumType))
        fromdcl = itypeGetTypeDcl(((StructNode*)fromdcl)->basetrait);
    if (fromdcl->tag == RefTag && todcl->tag == RefTag) {
        RefNode *fromref = (RefNode*)fromdcl;
        RefNode *toref = (RefNode*)todcl;
        INode *fromperm = fromref->perm && isTypeNode(fromref->perm) ? itypeGetTypeDcl(fromref->perm) : NULL;
        INode *toperm = toref->perm && isTypeNode(toref->perm) ? itypeGetTypeDcl(toref->perm) : NULL;
        return fromperm == (INode*)roPerm && toperm == (INode*)immPerm && !toref->permImmDefault
            && itypeGetTypeDcl(fromref->region) == borrowRef && itypeGetTypeDcl(toref->region) == borrowRef
            && itypeIsSame(fromref->vtexp, toref->vtexp);
    }
    if (fromdcl == todcl || fromdcl->tag != todcl->tag)
        return 0;
    Nodes *fromargs = itypeInstanceTypeArgs(fromdcl);
    Nodes *toargs = itypeInstanceTypeArgs(todcl);
    if (fromargs == NULL || toargs == NULL || fromargs->used != toargs->used)
        return 0;
    // The type an enum's variant was made through can be a different generic from the one named ('Some' for 'Option'), so the enum's own name is what agrees
    if (fromdcl->tag != StructTag || ((StructNode*)fromdcl)->namesym != ((StructNode*)todcl)->namesym)
        return 0;
    int found = 0;
    uint32_t cnt;
    INode **fromp = &nodesGet(fromargs, 0);
    INode **top = &nodesGet(toargs, 0);
    for (cnt = 0; cnt < fromargs->used; cnt++, fromp++, top++) {
        if (itypeIsSame(*fromp, *top))
            continue;
        if (!iexpImmBorrowWanted(*fromp, *top))
            return 0;
        found = 1;
    }
    return found;
}

// An owner of a borrow of a body of run-time length, 'Uni[&str]' (what 'Uni(view)'
// makes), given where the owner of the body itself is wanted: the hint saying
// how to own a copy of what it views, 'Uni[str](view)'. Empty otherwise.
static const char *iexpOwnedCopyHint(INode *fromtype, INode *totype) {
    static char hint[300];
    RefNode *owner = (RefNode*)itypeGetTypeDcl(fromtype);
    if (owner->tag != RefTag || itypeGetTypeDcl(owner->region) == (INode*)borrowRef)
        return "";
    RefNode *view = (RefNode*)itypeGetTypeDcl(owner->vtexp);
    if ((view->tag != RefTag && view->tag != ArrayRefTag) || itypeGetTypeDcl(view->region) != (INode*)borrowRef)
        return "";
    // '&str' is a reference to a body, '&Array[T]' a slice of elements
    int isarray = view->tag == ArrayRefTag;
    INode *elem = isarray ? view->vtexp : itypeLenBodyElem(view->vtexp);
    if (elem == NULL)
        return "";
    // The owner wanted, 'Uni[str]' or 'Uni[Array[T]]', refers to the body
    RefNode *wanted = (RefNode*)itypeGetTypeDcl(totype);
    if ((wanted->tag != RefTag && wanted->tag != ArrayRefTag)
        || itypeGetTypeDcl(wanted->region) == (INode*)borrowRef)
        return "";
    INode *wantelem = wanted->tag == ArrayRefTag ? wanted->vtexp : itypeLenBodyElem(wanted->vtexp);
    int wantarray = wanted->tag == ArrayRefTag || (wantelem != NULL && itypeIsArrayBody(wanted->vtexp));
    if (wantelem == NULL || wantarray != isarray || !itypeIsSame(wantelem, elem))
        return "";
    char body[200];
    if (isarray)
        snprintf(body, sizeof(body), "Array[%s]", itypeName(view->vtexp));
    else
        snprintf(body, sizeof(body), "%s", itypeName(view->vtexp));
    snprintf(hint, sizeof(hint), "; to own a copy of what it views, write '%s[%s](view)'",
        itypeName(owner->region), body);
    return hint;
}

// An owner as it is written, an instance it owns with its type arguments:
// 'Uni[Option[i32]]'
static void iexpOwnerSpell(char *buf, size_t size, RefNode *owner) {
    INode *region = itypeGetTypeDcl(owner->region);
    if (region->tag == StructTag && itypeGetTypeDcl(owner->vtexp)->tag == StructTag
        && refOwnerPermIsDefault(owner)) {
        char body[160];
        genericTypeSpell(body, sizeof(body), owner->vtexp);
        snprintf(buf, size, "%s[%s]", &((StructNode*)region)->namesym->namestr, body);
        return;
    }
    genericTypeSpell(buf, size, (INode*)owner);
}

// A new owner of one type ('Uni("abc")') given where an owner of another is
// wanted: both owners, as they are written. Empty otherwise.
static const char *iexpOwnerTypesHint(INode *node, INode *totype) {
    static char hint[400];
    if (node->tag != AllocateTag)
        return "";
    RefNode *from = (RefNode*)itypeGetTypeDcl(((IExpNode*)node)->vtype);
    RefNode *wanted = (RefNode*)itypeGetTypeDcl(totype);
    if (from->tag != RefTag || wanted->tag != RefTag || itypeGetTypeDcl(wanted->region) == (INode*)borrowRef
        || itypeIsSame(from->vtexp, wanted->vtexp))
        return "";
    char found[180];
    char want[180];
    iexpOwnerSpell(found, sizeof(found), from);
    iexpOwnerSpell(want, sizeof(want), wanted);
    snprintf(hint, sizeof(hint), " (found %s, wanted %s)", found, want);
    return hint;
}

// A hint to append to the message that expression 'node' was refused where
// 'totype' is wanted: when an owner of a borrow was given where an owner of a
// copy is wanted (iexpOwnedCopyHint), when a new owner of another type was
// given (iexpOwnerTypesHint), or when a plain '&' borrow was given where an '&imm' reference
// is wanted, it says to write '&imm' before the borrowed value (named, when the
// node is a borrow of one variable). Empty when that is not the cause. Words only:
// it decides nothing about what is accepted.
const char *iexpImmBorrowHint(INode *node, INode *totype) {
    static char hint[400];
    if (!isExpNode(node) || totype == unknownType || totype == noCareType)
        return "";
    const char *copy = iexpOwnedCopyHint(((IExpNode*)node)->vtype, totype);
    if (*copy)
        return copy;
    const char *owners = iexpOwnerTypesHint(node, totype);
    if (*owners)
        return owners;
    if (!iexpImmBorrowWanted(((IExpNode*)node)->vtype, totype))
        return "";
    // The borrow written: the node itself, or an argument of the call or literal
    // that wraps it ('Some(&n)'). A reference held in a variable has none to respell.
    INode *borrow = node->tag == BorrowTag ? node : NULL;
    if (borrow == NULL && (node->tag == FnCallTag || node->tag == TypeLitTag) && ((FnCallNode*)node)->args) {
        INode **argp;
        uint32_t cnt;
        for (nodesFor(((FnCallNode*)node)->args, cnt, argp)) {
            if (*argp && (*argp)->tag == BorrowTag) {
                borrow = *argp;
                break;
            }
        }
    }
    if (borrow == NULL)
        return "";
    if (((RefNode*)borrow)->vtexp && isNameUseNode(((RefNode*)borrow)->vtexp)) {
        Name *namesym = ((NameUseNode*)((RefNode*)borrow)->vtexp)->namesym;
        if (namesym) {
            snprintf(hint, sizeof(hint),
                "; a plain `&` borrow is read-only but not `imm`, so write `&imm %s` to lend it as imm",
                &namesym->namestr);
            return hint;
        }
    }
    return "; a plain `&` borrow is read-only but not `imm`, so write `&imm` before the borrowed value to lend it as imm";
}

// The two types of a refused value, " (found X, wanted Y)", written into buf; "" where the
// value has no type to name. An error message that names neither type leaves the reader
// bisecting (row 771).
const char *iexpMismatchTypes(char *buf, size_t size, INode *node, INode *totype) {
    buf[0] = '\0';
    if (!isExpNode(node) || totype == NULL)
        return buf;
    INode *found = ((IExpNode*)node)->vtype;
    if (found == NULL || found == unknownType || found == errorType || totype == unknownType)
        return buf;
    // Only a type itypeName can name: it reports a compiler defect for one with no name (a lazy parameter's)
    INode *foundtag = itypeGetTypeDcl(found), *wantedtag = itypeGetTypeDcl(totype);
    switch (foundtag->tag) {
    case StructTag: case IntNbrTag: case UintNbrTag: case FloatNbrTag: case FnSigTag: case ArrayTag:
    case VectorTag: case RefTag: case VirtRefTag: case ArrayRefTag: case PtrTag: case TTupleTag:
        break;
    default:
        return buf;
    }
    switch (wantedtag->tag) {
    case StructTag: case IntNbrTag: case UintNbrTag: case FloatNbrTag: case FnSigTag: case ArrayTag:
    case VectorTag: case RefTag: case VirtRefTag: case ArrayRefTag: case PtrTag: case TTupleTag:
        break;
    default:
        return buf;
    }
    char foundname[200];
    // Two sizes of one generic are named alike unless their arguments are said
    if (genericHasNumberArg(found) || genericHasNumberArg(totype)) {
        char wantedname[200];
        genericTypeSpell(foundname, sizeof(foundname), found);
        genericTypeSpell(wantedname, sizeof(wantedname), totype);
        snprintf(buf, size, " (found %s, wanted %s)", foundname, wantedname);
        return buf;
    }
    snprintf(foundname, sizeof(foundname), "%s", itypeName(found));
    snprintf(buf, size, " (found %s, wanted %s)", foundname, itypeName(totype));
    return buf;
}

const char *iexpSizeTypes(char *buf, size_t size, INode *node, INode *totype) {
    buf[0] = '\0';
    if (isExpNode(node) && totype != NULL && totype != unknownType) {
        INode *found = ((IExpNode*)node)->vtype;
        if (found != NULL && found != unknownType && found != errorType
            && (genericHasNumberArg(found) || genericHasNumberArg(totype)))
            iexpMismatchTypes(buf, size, node, totype);
    }
    return buf;
}

// Report that expression 'node' was refused where 'totype' is wanted
void iexpMismatchMsg(INode *node, INode *totype, int code, const char *msg) {
    int whycode;
    char *why = isExpNode(node) ? fnSigConvRefusal(((IExpNode*)node)->vtype, totype, &whycode) : NULL;
    char privwhy[400];
    if (why)
        fnSigRefusalMsg(node, whycode, why);
    else if (isExpNode(node) && structPrivateRefWhy(privwhy, sizeof(privwhy), ((IExpNode*)node)->vtype, totype))
        errorMsgNode(node, ErrorPrivateMatch, "%s.%s", msg, privwhy);
    else if (isExpNode(node) && structDefaultRefWhy(privwhy, sizeof(privwhy), ((IExpNode*)node)->vtype, totype))
        errorMsgNode(node, code, "%s.%s", msg, privwhy);
    else {
        char types[460];
        errorMsgNode(node, code, "%s%s%s", msg, iexpImmBorrowHint(node, totype),
            iexpMismatchTypes(types, sizeof(types), node, totype));
    }
}

// Used by 'if' and 'loop'/break to infer the type in common across all branches,
// one branch at a time. Errors on bad type match and returns Match condition.
// - expectType is the final type expected by receiver
// - maybeType is the inferred type in common
// - from is the current branch whose type is being examined
int iexpMultiInfer(INode *expectType, INode **maybeType, INode **from) {
    INode *fromType = iexpGetTypeDcl(*from);
    // If the type does not matter, we are good with anything
    if (expectType == noCareType)
        return EqMatch;

    // A branch already reported as bad contributes nothing to the type in
    // common, and must not be compared against the branches that are still good
    if (fromType == errorType)
        return EqMatch;

    // when we need a specific type, but don't care which one,
    // we need to find the type in common between this and previous branches
    if (expectType == unknownType) {
        // A type carrying brands is kept as the use that names them: the
        // declaration names none, and the branches must agree on them
        INode *fromUse = ((IExpNode *)*from)->vtype;
        if ((*maybeType) == unknownType) {
            *maybeType = lifeTypeHasBrands(fromUse) ? fromUse : fromType;  // First branch
            return EqMatch;
        }
        else {
            if (itypeIsSame(*maybeType, fromType)) {
                if (lifeInvariantSeen && !lifeBrandsCoerce(fromUse, *maybeType, *from))
                    return NoMatch;
                return EqMatch;
            }
            // Try to find some supertype exists between the two types
            INode *superType = itypeFindSuper(*maybeType, fromType);
            if (superType) {
                *maybeType = superType;
                return ConvSubtype;
            }
            else {
                if (closureInferring)
                    errorMsgNode(*from, ErrorClosureRet,
                        "The paths of this closure give different types, so its return type cannot be read off them: write the closure's return type, as in 'fn (x: i32) i32 { ... }'.");
                else {
                    char why[600];
                    INode *sofar = itypeGetTypeDcl(*maybeType);
                    errorMsgNode(*from, ErrorInvType, "Branch's expression type inconsistent with other branches.%s",
                        sofar->tag == RefTag || sofar->tag == VirtRefTag ? refNoSuperWhy(why, sizeof(why), sofar, fromType) : "");
                }
                return NoMatch;
            }
        }
    }

    // When we have an expected type, ensure this branch matches
    TypeCompare match = iexpMatches(from, expectType, Coercion);
    if (match == NoMatch) {
        iexpMismatchMsg(*from, expectType, ErrorInvType, "Expression type does not match expected type.");
        return NoMatch;
    }
    // Still figure out the type in common among branches
    if ((*maybeType) == unknownType) {
        *maybeType = fromType;  // First branch
        return match;
    }
    else {
        if (!itypeIsSame(*maybeType, fromType))
            *maybeType = expectType; // Set type-in-common as expected supertype
        return match;
    }
}

// Used by 'if' and 'block/loop'/break to infer the type in common across all branches,
// one branch at a time. Errors on bad type match and returns Match condition.
// - expectType is the final type expected by receiver (or else NoCareType)
// - inferredType is the inferred supertype in common
// - fromexp is the current expression node whose type is being examined
// - oldMatch is the current match status on whether all branches match or not
int iexpMultiCoerceInfer(TypeCheckState *pstate, INode *expectType, INode **inferredType, INode **fromexp, int oldMatch) {
    inodeTypeCheck(pstate, fromexp, expectType);
    return iexpMultiCheckedCoerceInfer(expectType, inferredType, fromexp, oldMatch);
}

// iexpMultiCoerceInfer for an expression already type checked
int iexpMultiCheckedCoerceInfer(INode *expectType, INode **inferredType, INode **fromexp, int oldMatch) {
    if (!iexpCheckedCoerce(expectType, fromexp)) {
        iexpMismatchMsg(*fromexp, expectType, ErrorInvType, "Expression does not match expected type.");
        return NoMatch;
    }
    else if (!isExpNode(*fromexp)) {
        return NoMatch;
    }
    else {
        switch (iexpMultiInfer(expectType, inferredType, fromexp)) {
        case NoMatch:
            return NoMatch;
        case CastSubtype:
            return oldMatch == NoMatch? NoMatch : CastSubtype;
        case ConvSubtype:
            return oldMatch == NoMatch? NoMatch : ConvSubtype;
        default:
            return oldMatch;
        }
    }
}

// Ensure it is a lval, return error and 0 if not.
int iexpIsLval(INode *lval) {
    if (isNameUseNode(lval) && isExpNode(lval))
        return 1;
    switch (lval->tag) {
    case StringLitTag:
    case DerefTag:
        return 1;
    case ArrIndexTag:
        // A mask's lane is a bool read from the mask, not a place in it
        if (vectorIsMaskLane(lval))
            return 0;
        return iexpIsLval(((FnCallNode *)lval)->objfn);
    case FldAccessTag:
        return iexpIsLval(((FnCallNode *)lval)->objfn);
    case FnCallTag:
        // A call already reported as bad is not reported again as no place
        return ((IExpNode *)lval)->vtype == errorType;
    case CastTag:
        // An owner of 'Array[T]' lent as the slice it is indexed through
        // (fnCallBodyAsSlice) is the owner's place
        if (!(lval->flags & FlagConvert) && iexpGetTypeDcl(lval)->tag == ArrayRefTag
            && iexpGetTypeDcl(((CastNode *)lval)->exp)->tag == RefTag)
            return iexpIsLval(((CastNode *)lval)->exp);
        return 0;
    default:
        return 0;
    }
}

// Ensure it is a lval, return error and 0 if not.
int iexpIsLvalError(INode *lval) {
    if (iexpIsLval(lval))
        return 1;
    if (vectorIsMaskLane(lval))
        errorMsgNode(lval, ErrorVectorIndex,
            "A mask's lane is read, 'm[i]', and is not a place to write: build the mask with a comparison, or choose lanes with select(a, b).");
    else
        errorMsgNode(lval, ErrorBadLval, "Expression must be lval");
    return 0;
}

// A place reached through the borrowed reference 'refexp' lives as long as the
// reference's lifetime says, not as long as whatever holds the reference: what a
// borrowed parameter points at is the caller's however it is reached. The
// lifetime is on the reference's type where the reference is held in no
// variable -- a borrow expression or a call's result, typed by borrowTypeCheck or
// fnCallFinalizeArgs -- and where it is the whole value of a variable whose type
// says what it holds: a parameter's type carries the caller band, and nothing
// shorter may be stored into it; an immutable local's carries its initializer's
// (varDclTypeCheck). A mutable local may since have been given a borrow its type
// does not record, so a store through one keeps the scope of the variable holding
// it, and so does a place reached through one held in a field or an element,
// which carries no lifetime of its own (the field's declared type is shared). A
// borrow of a place reached through a mutable local reads the lifetime its type
// records, as the local itself does when it is returned or handed on: a
// borrow it was later given is followed by the loan walk (flowloan.c), which
// refuses it returned past what it was borrowed from. A place reached through
// an owning reference lives as long as the owner's holder.
static void iexpScopeThroughRef(INode *refexp, INode *lvalvar, RefNode *reftype, uint16_t *scope, int stored) {
    if (reftype->region != borrowRef)
        return;
    if (lvalvar == NULL)
        *scope = reftype->scope;
    else if (isNameUseNode(refexp) && lvalvar->tag == VarDclTag) {
        VarDclNode *var = (VarDclNode *)lvalvar;
        if (var->scope == 1 || !(permGetFlags(var->perm) & MayWrite) || (!stored && reftype->scope > 0))
            *scope = reftype->scope;
    }
}

// A store into a place reached through a raw pointer, whether the pointer is a
// variable, a parameter, a field of one or a call's result: the holder is what the
// pointer points at, not the variable that holds the pointer, and nothing the
// pointer's type says ties that to a lifetime of this function. A type that names
// no lifetime is read as global (Jon, 18 Nov 2026), so the place is held for the
// global scope (0) and a borrow stored there must be global, as for a place with no
// variable at its root. A borrow of the place (not a store) keeps the scope the
// path gave it.
static void iexpScopeThroughPtr(uint16_t *scope, int stored) {
    if (stored)
        *scope = 0;
}

// Is this place reached through a borrowed reference, a slice or a virtual
// reference: the value it holds is where a loan points, and what is lent of it
// is held to that loan's permission? An owner whose own permission is shared
// and writable ('Rc[mut, T]', 'Arc[mut, T]') is a shared path as well
// (mem-borrowing.html#freezing, "What a borrow leaves its source free to do"): another name
// for the owner reaches the same value. A lock permission is not one: its value
// is reached only through the lock's guard.
int iexpPathThroughBorrow(INode *lval) {
    for (;;) {
        INode *obj;
        if (lval->tag == FldAccessTag || lval->tag == ArrIndexTag)
            obj = ((FnCallNode *)lval)->objfn;
        else if (lval->tag == DerefTag)
            obj = ((StarNode *)lval)->vtexp;
        else
            return 0;
        if (!isExpNode(obj))
            return 0;
        INode *objtype = iexpGetTypeDcl(obj);
        if (((objtype->tag == RefTag || objtype->tag == ArrayRefTag) && itypeGetTypeDcl(((RefNode*)objtype)->region) == (INode*)borrowRef)
            || objtype->tag == VirtRefTag)
            return 1;
        if (objtype->tag == RefTag && itypeGetTypeDcl(((RefNode*)objtype)->region) != (INode*)borrowRef) {
            INode *ownerperm = itypeGetTypeDcl(((RefNode*)objtype)->perm);
            if (ownerperm->tag == PermTag && !permIsLock(ownerperm) && (permGetFlags(ownerperm) & MayWrite)
                && ownerperm != (INode*)uniPerm && ownerperm != (INode*)newPerm)
                return 1;
        }
        lval = obj;
    }
}

// The first reference, from the place outward, that the place 'lval' is reached
// through and that is not 'uni': a borrow of any other permission, a slice or a
// virtual reference likewise, an owner whose permission is not 'uni' ('Rc[mut,
// T]'). Its type is answered, NULL where every link is 'uni' or the place is
// reached through none (a variable, a field of a value held by value). A 'uni'
// reference is the one name for what it points at; a '&uni' field is seen
// only through such links (mem-permissions.html#view, "Viewpoint Adaptation"). A lock
// permission is not asked: its value is reached only by the lock's guard, a
// '&mut' that is asked.
INode *iexpPathNonUniLink(INode *lval) {
    for (;;) {
        INode *obj;
        if (lval->tag == FldAccessTag || lval->tag == ArrIndexTag)
            obj = ((FnCallNode *)lval)->objfn;
        else if (lval->tag == DerefTag)
            obj = ((StarNode *)lval)->vtexp;
        else
            return NULL;
        if (!isExpNode(obj))
            return NULL;
        INode *objtype = iexpGetTypeDcl(obj);
        if (objtype->tag == RefTag || objtype->tag == ArrayRefTag || objtype->tag == VirtRefTag) {
            INode *perm = itypeGetTypeDcl(((RefNode*)objtype)->perm);
            if (perm->tag == PermTag && !permIsLock(perm)
                && perm != (INode*)uniPerm && perm != (INode*)newPerm)
                return objtype;
        }
        lval = obj;
    }
}

// Does every reference the place 'lval' is reached through grant write? A
// reference that only reads ('&', '&imm', a read-only virtual reference or slice,
// a 'Uni[imm, T]') on the way makes the place one nothing is written through,
// whatever the place's own slot says: whether the slot can be assigned to (an
// 'let' field, a variable) is another matter, and does not reach what a
// reference held in it points at. A lock permission is not asked: its value is
// reached only by the lock's guard.
int iexpReachWrites(INode *lval) {
    for (;;) {
        INode *obj;
        if (lval->tag == FldAccessTag || lval->tag == ArrIndexTag)
            obj = ((FnCallNode *)lval)->objfn;
        else if (lval->tag == DerefTag)
            obj = ((StarNode *)lval)->vtexp;
        else
            return 1;
        if (!isExpNode(obj))
            return 1;
        INode *objtype = iexpGetTypeDcl(obj);
        if (objtype->tag == RefTag || objtype->tag == ArrayRefTag || objtype->tag == VirtRefTag) {
            INode *perm = itypeGetTypeDcl(((RefNode*)objtype)->perm);
            if (perm->tag == PermTag && !permIsLock(perm) && !(permGetFlags(perm) & MayWrite)
                && !((RefNode*)objtype)->capture)
                return 0;
        }
        lval = obj;
    }
}

// The permission of what a borrowed reference held in the place 'refexp' points
// at, 'refperm' being the reference's own. The reference's permission is what it
// grants its holder; a place reached through a borrow grants only what that borrow
// let it be held with, so the permission is the intersection of all those along
// the path (mem-permissions.html#view, "Viewpoint Adaptation"): a '&mut' held in a place
// reached through a '&' (or a '&imm') lends '&' and reads, no more (a '&uni' field
// is not seen through one at all: fnCallUniFieldSeen). A place
// not reached through a borrow (a variable, or a field of a value held by value:
// it holds the reference as its own), one reached through references that all
// grant write, and a reference that already grants no write keep the reference's.
// One exception to keeping it: a '&uni' held in a place reached through a
// reference that writes but is not 'uni' ('*r' for an 'r &mut &uni List') is a
// '&mut', since others may reach the same place: it lends '&mut' and no '&uni'.
static INode *iexpViewpointPerm(INode *refexp, INode *refperm) {
    if (!(permGetFlags(refperm) & MayWrite) || permIsLock(refperm))
        return refperm;
    if (iexpPathThroughBorrow(refexp) && !iexpReachWrites(refexp))
        return (INode*)roPerm;
    if (itypeGetTypeDcl(refperm) == (INode*)uniPerm && iexpPathNonUniLink(refexp))
        return (INode*)mutPerm;
    return refperm;
}

// Extract lval variable, scope and overall permission from lval, for a borrow
// of the place ('stored' 0) or a store into it ('stored' 1). The two differ only
// at a parameter.
static INode *iexpLvalInfo(INode *lval, INode **lvalperm, uint16_t *scope, int stored) {
    // A variable or named function node
    if (isNameUseNode(lval) && isExpNode(lval)) {
        INode *lvalvar = ((NameUseNode *)lval)->dclnode;
        if (lvalvar->tag == VarDclTag) {
            VarDclNode *var = (VarDclNode *)lvalvar;
            *lvalperm = var->perm;
            // A parameter (scope 1) is the function's own storage, gone at its
            // return like a local of its top block: a borrow of it, of 'self' by
            // value or of what an owner passed by value owns lives in that block
            // (2), usable anywhere in the function and never handed back. Only
            // what a borrowed parameter points at is the caller's, reached
            // through it (iexpScopeThroughRef). A store into a parameter, or
            // into a part of it held by value, is held to the caller band all
            // the same: what is stored can be read back out with the lifetime
            // its type gives -- a borrowed parameter's is the caller band, and
            // a field's carries none yet -- so nothing shorter-lived goes there.
            *scope = (var->scope == 1 && !stored) ? 2 : var->scope;
        }
        else {
            *lvalperm = (INode*)opaqPerm; // Function
            *scope = 0;
        }
        return lvalvar;
    }
    switch (lval->tag) {
    case DerefTag:
    {
        INode *refexp = ((StarNode *)lval)->vtexp;
        INode *lvalvar = iexpLvalInfo(refexp, lvalperm, scope, stored);
        RefNode *vtype = (RefNode*)iexpGetTypeDcl(refexp);
        if (vtype->tag == RefTag || vtype->tag == ArrayRefTag || vtype->tag == VirtRefTag) {
            // An owner held in a place reached through a borrow that does not
            // hold the place alone ('ro', 'imm', or 'mut', which others share)
            // lends no more than that borrow lets: its own permission is what
            // it grants a holder of the place, not one reading through a loan.
            // So an owner reached through a '&mut' lends '&mut' at most, never
            // '&uni' or '&imm': the shared path may be used to replace the
            // owner and end what was lent.
            int ownerShared = vtype->region != borrowRef && !permIsLock(*lvalperm) && !permIsLock(vtype->perm)
                && (permGetFlags(vtype->perm) & MayWrite)
                && itypeGetTypeDcl(*lvalperm) != (INode*)uniPerm && itypeGetTypeDcl(*lvalperm) != (INode*)newPerm
                && iexpPathThroughBorrow(refexp);
            if (!ownerShared)
                *lvalperm = itypeGetTypeDcl(vtype->region) == (INode*)borrowRef ? iexpViewpointPerm(refexp, vtype->perm) : vtype->perm;
            iexpScopeThroughRef(refexp, lvalvar, vtype, scope, stored);
        }
        else if (vtype->tag == PtrTag) {
            *lvalperm = (INode*)mutPerm;
            iexpScopeThroughPtr(scope, stored);
        }
        return lvalvar;
    }

    // Array element (obj[2])
    case ArrIndexTag:
    {
        FnCallNode *element = (FnCallNode *)lval;
        // flowLoadValue(fstate, nodesFind(element->args, 0), 0);
        INode *lvalvar = iexpLvalInfo(element->objfn, lvalperm, scope, stored);
        INode *objtype = iexpGetTypeDcl(element->objfn);
        // Indexing through any reference takes the permission from the
        // reference, exactly as DerefTag does. RefTag belongs here because a
        // reference to a fixed-size array is indexed without an explicit
        // dereference; leaving it out took the permission of the variable
        // holding the reference instead, so 'v[0] = x' on a '&mut Array[i32, 3]'
        // parameter was refused while '(*v)[0] = x' was allowed.
        if (objtype->tag == ArrayRefTag || objtype->tag == RefTag) {
            *lvalperm = itypeGetTypeDcl(((RefNode*)objtype)->region) == (INode*)borrowRef
                ? iexpViewpointPerm(element->objfn, ((RefNode*)objtype)->perm) : ((RefNode*)objtype)->perm;
            iexpScopeThroughRef(element->objfn, lvalvar, (RefNode*)objtype, scope, stored);
        }
        else if (objtype->tag == PtrTag) {
            *lvalperm = (INode*)mutPerm;
            iexpScopeThroughPtr(scope, stored);
        }
        return lvalvar;
    }

    // Field access (obj.prop)
    case FldAccessTag:
    {
        FnCallNode *element = (FnCallNode *)lval;
        // A field of a place with no variable at its root -- reached through
        // the reference a call returned -- still takes the permission and the
        // lifetime the steps below give it; only the variable is absent.
        INode *lvalvar = iexpLvalInfo(element->objfn, lvalperm, scope, stored);
        // A field reached through a virtual reference takes the permission from
        // the reference, exactly as DerefTag does for a plain one. It has to be
        // done here because no dereference is injected for a virtual reference:
        // derefInject rewrites only RefTag and PtrTag receivers, so the field
        // access keeps the virtual reference as its objfn and the permission
        // would otherwise be that of the binding holding it.
        RefNode *objtype = (RefNode*)iexpGetTypeDcl(element->objfn);
        if (objtype->tag == VirtRefTag) {
            *lvalperm = iexpViewpointPerm(element->objfn, objtype->perm);
            iexpScopeThroughRef(element->objfn, lvalvar, objtype, scope, stored);
        }
        // Downgrade overall static permission if the field may not be written.
        // Ask the permission for its flags rather than comparing node pointers:
        // a permission written in source is a name use wrapping the singleton,
        // so only a compiler-synthesized field would ever match by identity.
        // A tuple element is reached by index rather than by name, so it has no
        // field declaration to ask.
        if (isNameUseNode(element->methfld)) {
            INode *flddcl = ((NameUseNode *)element->methfld)->dclnode;
            if (flddcl->tag == FieldDclTag) {
                // A field whose declaration wrote no permission keeps
                // unknownType: parseFieldDcl takes a default permission and
                // never applies it. Unwrap and check for a real one rather than
                // handing that to permGetFlags, whose assert that it was given a
                // permission is nothing in a Release build -- it would read a
                // flag word out of an AbsenceNode. Which permissions a field may
                // carry, and what an unwritten one should mean, are open in
                // workitems/permissions.md.
                INode *fldperm = itypeGetTypeDcl(((FieldDclNode*)flddcl)->perm);
                if (fldperm->tag == PermTag && !(permGetFlags(fldperm) & MayWrite))
                    *lvalperm = (INode*)roPerm;
            }
        }
        return lvalvar;
    }

    // No other node is an lval. The root of a place reached through a call's
    // result or a raw pointer holds no variable, so nothing says how long the
    // place lives: it may live as long as the program, the global scope (0), so
    // a borrow stored into it must be global. Every caller reads the scope, and
    // the arms above that go through a reference overwrite it.
    default:
        *scope = 0;
        return NULL;
    }
}

// Extract lval variable, scope and overall permission from lval. The scope is
// the lifetime a borrow of the place has.
INode *iexpGetLvalInfo(INode *lval, INode **lvalperm, uint16_t *scope) {
    return iexpLvalInfo(lval, lvalperm, scope, 0);
}

// The same for a place stored into, whose scope is the lifetime a borrowed
// reference stored there must have at least
INode *iexpGetStoreLvalInfo(INode *lval, INode **lvalperm, uint16_t *scope) {
    return iexpLvalInfo(lval, lvalperm, scope, 1);
}

// Are types the same (no coercion)
int iexpSameType(INode *to, INode **from) {
    if (!itypeIsSame(iexpGetTypeDcl(to), iexpGetTypeDcl(*from)))
        return 0;
    // The same type carries the same brands: a swap of two arenas would hand
    // each one's keys the other
    if (lifeInvariantSeen && isExpNode(to) && isExpNode(*from))
        lifeBrandsCoerce(((IExpNode*)*from)->vtype, ((IExpNode*)to)->vtype, *from);
    return 1;
}

// Return true if value uses move semantics
int iexpIsMove(INode *node) {
    return itypeIsMove(((IExpNode *)node)->vtype);
}
