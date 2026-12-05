/** Handling for the borrowed array reference (slice) type, '&Array[T]'
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"

// Serialize an array reference type
void arrayRefPrint(RefNode *node) {
    inodeFprint("&Array(");
    inodePrintNode(node->region);
    inodeFprint(" ");
    inodePrintNode((INode*)node->perm);
    inodeFprint(" ");
    inodePrintNode(node->vtexp);
    inodeFprint(")");
}

// Serialize a dereferenced array reference: the slice itself, so the same
// three parts as the reference without its '&'
void arrayDerefPrint(RefNode *node) {
    inodeFprint("Array(");
    inodePrintNode(node->region);
    inodeFprint(" ");
    inodePrintNode((INode*)node->perm);
    inodeFprint(" ");
    inodePrintNode(node->vtexp);
    inodeFprint(")");
}

// Name resolution of an array reference node. Every one is borrowed ('&[]'):
// there is no owning array reference, so one whose operand is not a type is
// a borrow building a slice, '&[]x'. One whose operand is a type is the
// retired spelling of the slice type, '&[]T' for '&Array[T]', which is refused
// here, where a type is told from a value (a generic parameter counts as a
// type: a template's '&[]T' would otherwise pass as a borrow until it is
// instantiated). The node is kept as the slice type it means, so that the
// compile goes on and reports what else is wrong.
void arrayRefNameRes(NameResState *pstate, RefNode *node) {
    inodeNameRes(pstate, &node->region);
    inodeNameRes(pstate, (INode**)&node->perm);
    inodeNameRes(pstate, &node->vtexp);

    int isType = isTypeNode(node->vtexp) || inodeIsProvisionalType(node->vtexp);
    if (node->bracketSpelled && isType) {
        errorMsgNode((INode*)node, ErrorSliceSpelling,
            "A slice is spelled '&Array[T]', not '&[]T': '&[]mut T' is now '&mut Array[T]', and a lifetime goes after the '&' as on any borrow, '&'a mut Array[T]'.");
        node->bracketSpelled = 0;
    }

    // If this is not a reference type, turn it into a borrow constructor
    if (!isTypeNode(node->vtexp))
        node->tag = ArrayBorrowTag;
}

// Type check an array reference node
void arrayRefTypeCheck(TypeCheckState *pstate, RefNode *node) {
    if (node->perm == unknownType)
        node->perm = newPermUseNode(roPerm);
    itypeTypeCheck(pstate, &node->region);
    refRegionCheck(&node->region);
    itypeTypeCheck(pstate, (INode**)&node->perm);
    if (node->vtexp) {
        refTargetTypeCheck(pstate, &node->vtexp, NULL);
        // A slice steps from one element to the next by the element's size
        INode *unsizedenum = itypeHeldUnsizedEnum(node->vtexp);
        if (unsizedenum)
            itypeUnsizedEnumMsg((INode*)node, unsizedenum, "held in a slice");
        // A slice spelled out in source must acquire the same move semantics as
        // the identical type a borrow builds, which goes through
        // newRefNodeFull. refAdoptInfections reads vtexp, so it stays guarded.
        refAdoptInfections(node);
        regionTracedRefNote(node);
    }

    // Normalize reference type and point to its metadata
    node->typeinfo = typetblFind((INode*)node, refTypeInfoAlloc);
}

// Compare two reference signatures to see if they are equivalent
int arrayRefIsSame(RefNode *node1, RefNode *node2) {
    return itypeIsSame(node1->vtexp, node2->vtexp)
        && permIsSame(node1->perm, node2->perm)
        && itypeIsSame(node1->region, node2->region);
}

// Calculate hash for a structural reference type
size_t arrayRefHash(RefNode *node) {
    // Hash the element type, which is 'vtexp'; see refHash. A slice written
    // without one has no element type to hash.
    size_t hash = 5381 + node->tag;
    hash = ((hash << 5) + hash) ^ itypeHash(node->region);
    hash = ((hash << 5) + hash) ^ itypeHash(node->perm);
    return ((hash << 5) + hash) ^ (node->vtexp ? itypeHash(node->vtexp) : 0);
}

// Compare two reference signatures to see if they are equivalent at runtime
int arrayRefIsRunSame(RefNode *node1, RefNode *node2) {
    return itypeIsSame(node1->vtexp, node2->vtexp)
        && itypeIsRunSame(node1->perm, node2->perm)
        && itypeIsRunSame(node1->region, node2->region);
}

// Will from reference coerce to a to reference (we know they are not the same)
TypeCompare arrayRefMatches(RefNode *to, RefNode *from, SubtypeConstraint constraint) {
    return refMatches(to, from, constraint);
}

// Will from reference coerce to a to arrayref (we know they are not the same)
// At best, we get ConvSubtype, because a conversion is needed to convert ref to arrayref
TypeCompare arrayRefMatchesRef(RefNode *to, RefNode *from, SubtypeConstraint constraint) {
    // A borrow of 'str' is a slice of bytes already: the same pointer and count.
    // It converts to '&Array[u8]' wherever one is wanted (the permission may only
    // narrow, so a '&imm str' is no '&mut Array[u8]'), but not back: bytes need not
    // be UTF-8, so '&Array[u8]' to '&str' is the explicit 'as'.
    //
    // An owner or a borrow of 'Array[T]', the body of a run-time length, is a
    // slice of its elements in the same way, and lends as any owner lends a
    // borrow, so its region may be any.
    INode *fromelem;
    int frombody = 0;
    if (refIsFat(from)) {
        if (!itypeIsArrayBody(from->vtexp)) {
            if (itypeGetTypeDcl(from->region) != borrowRef || to->vtexp == NULL || !itypeIsSame(to->vtexp, (INode*)u8Type)
                || permMatches(to->perm, from->perm) == NoMatch)
                return NoMatch;
            return CastSubtype;
        }
        fromelem = itypeLenBodyElem(from->vtexp);
        frombody = 1;
    }
    else {
        // From type must be a reference to
        // An alias names the array it stands for: resolve it before testing the tag
        ArrayNode *arraytype = (ArrayNode*)itypeGetTypeDcl(from->vtexp);
        if (arraytype->tag != ArrayTag)
            return NoMatch;
        fromelem = arrayElemType((INode*)arraytype);
    }

    // Start with matching the references' regions
    if (regionMatches(to->region, from->region, constraint) == NoMatch)
        return NoMatch;

    // Now their permissions
    if (permMatches(to->perm, from->perm) == NoMatch)
        return NoMatch;

    // Now we get to value-type (which might include lifetime).
    // The variance of this match depends on the mutability/read permission of the reference
    TypeCompare match;
    switch (permGetFlags(to->perm) & (MayWrite | MayRead)) {
    case 0:
    case MayRead:
        if (refHeldMoveSeenAsCopy(to->vtexp, fromelem))
            return NoMatch;
        match = itypeMatches(to->vtexp, fromelem, constraint); // covariant
        break;
    case MayWrite:
        match = itypeMatches(fromelem, to->vtexp, constraint); // contravariant
        break;
    case MayRead | MayWrite:
        return itypeIsSame(to->vtexp, fromelem) ? (frombody ? CastSubtype : ConvSubtype) : NoMatch; // invariant
    }
    switch (match) {
    case EqMatch:
    case CastSubtype:
        return frombody ? CastSubtype : ConvSubtype;
    case ConvSubtype:
        return constraint == Monomorph ? ConvSubtype : NoMatch;
    default:
        return NoMatch;
    }
}
