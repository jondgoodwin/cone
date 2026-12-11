/** The cloning pass
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "ir.h"

// Deep copy a node
INode *cloneNode(CloneState *cstate, INode *nodep) {
    if (nodep == NULL)
        return NULL;

    INode *node;
    // A use of a generic parameter is replaced by a clone of the argument its
    // name is hooked to. Every other name use clones as the same struct,
    // re-pointed at the cloned declaration.
    //
    // One exception: in a copy of a template -- a generic type's macro, copied
    // along with the instance's methods -- cloneMacroDclNode hooks each of the
    // macro's own parameters to its copy, and a use of one is copied as a use of
    // that copy rather than substituted.
    //
    // The use must name the parameter itself. A use of a type alias whose
    // target is a parameter -- 'alias Item = T' in a generic module, used as
    // 'Item' -- is a use of the alias, whose own copy substitutes the
    // parameter; its name is hooked to nothing, and reading it as the
    // parameter cloned nothing at all
    //
    // A macro's plain parameter is hooked to the variable its expansion binds
    // the argument to (macroExpand), and a use of it is copied as a use of that
    // variable, keeping the use's own place.
    if (isNameUseNode(nodep) && ((NameUseNode*)nodep)->dclnode
        && ((NameUseNode*)nodep)->dclnode->tag == GenVarDclTag) {
        INode *hooked = ((NameUseNode*)nodep)->namesym->node;
        int ownuse = hooked && (hooked->tag == GenVarDclTag
            || (hooked->tag == VarDclTag && (hooked->flags & FlagMacroBind)));
        if (!ownuse) {
            // A type argument is the use's own source, resolved where the use is: a
            // 'Self' in it (a trait's default naming 'Wrap[Self]') is the type the
            // default was taken into, and is not repointed at the type being
            // instantiated or taken in here
            INode *svself = cstate->selftype;
            cstate->selftype = NULL;
            // A generic's type argument loses an array's written shape, which
            // its shared instance cannot keep (arrayTypeUnshaped)
            if (cstate->srcsite == NULL) {
                INode *argcopy = arrayTypeUnshaped(cstate, cloneNode(cstate, hooked));
                cstate->selftype = svself;
                // Mark the copy's head name, so a construction of it is told from one of a type written in the body
                INode *head = argcopy;
                while (head && head->tag == FnCallTag && ((FnCallNode*)head)->objfn)
                    head = ((FnCallNode*)head)->objfn;
                if (head && isNameUseNode(head))
                    head->flags |= FlagInstArg;
                return argcopy;
            }
            // A macro's argument is the use's own source, not the macro's: it
            // keeps its own place, where 'srcLine()' in it answers, and is not
            // marked as instantiated by the use, so a macro used in it is known
            // not to be one the body wrote (macroSrcSite)
            INode *srcsite = cstate->srcsite;
            INode *instnode = cstate->instnode;
            cstate->srcsite = NULL;
            cstate->instnode = NULL;
            INode *arg = cloneNode(cstate, hooked);
            cstate->srcsite = srcsite;
            cstate->instnode = instnode;
            cstate->selftype = svself;
            return arg;
        }
        node = cloneNameUseNode(cstate, (NameUseNode *)nodep);
        ((NameUseNode*)node)->dclnode = hooked;
    }
    else if (isNameUseNode(nodep)) {
        node = cloneNameUseNode(cstate, (NameUseNode *)nodep);
        // For a trait's members taken into a type, repoint 'Self' to the struct node
        if (cstate->selftype && ((NameUseNode*)node)->namesym == selfTypeName)
            ((NameUseNode*)node)->dclnode = cstate->selftype;
    }
    else switch (nodep->tag) {
    case AssignTag:
        node = cloneAssignNode(cstate, (AssignNode *)nodep); break;
    case SwapTag:
        node = cloneSwapNode(cstate, (SwapNode *)nodep); break;
    case BlockTag:
        node = cloneBlockNode(cstate, (BlockNode *)nodep); break;
    case CastTag:
    case IsTag:
        node = cloneCastNode(cstate, (CastNode *)nodep); break;
    case DerefTag:
    case StarTag:
        node = cloneStarNode(cstate, (StarNode *)nodep); break;
    case FnCallTag:
    case ArrIndexTag:
    case FldAccessTag:
    case TypeLitTag:
        node = cloneFnCallNode(cstate, (FnCallNode *)nodep); break;
    case IfTag:
        node = cloneIfNode(cstate, (IfNode *)nodep); break;
    case NotLogicTag:
    case OrLogicTag:
    case AndLogicTag:
        node = cloneLogicNode(cstate, (LogicNode *)nodep); break;
    case AwaitTag:
        node = cloneAwaitNode(cstate, (AwaitNode *)nodep); break;
    case YieldTag:
        node = cloneYieldNode(cstate, (YieldNode *)nodep); break;
    case DestructTag:
        node = cloneDestructNode(cstate, (DestructNode *)nodep); break;
    case SelfActorTag:
        node = (INode *)newSelfActorNode();
        inodeLexCopy(node, nodep);
        break;
    case ClosureTag:
        node = cloneClosureNode(cstate, (ClosureNode *)nodep); break;
    case NamedValTag:
        node = cloneNamedValNode(cstate, (NamedValNode *)nodep); break;
    case OfEntryTag: case FillEntryTag: case PairEntryTag: case EachEntryTag: case YieldEntryTag:
        node = cloneEntryNode(cstate, (EntryNode *)nodep); break;
    case SizeofTag:
        node = cloneSizeofNode(cstate, (SizeofNode *)nodep); break;
    case IntrinsicTag:
        node = cloneIntrinsicNode(cstate, (IntrinsicNode *)nodep); break;
    case VTupleTag:
        node = cloneTupleNode(cstate, (TupleNode *)nodep); break;
    case NilLitTag:
        node = cloneNilLitNode(cstate, (NilLitNode *)nodep); break;
    case NullLitTag:
        node = cloneNullLitNode(cstate, (NullLitNode *)nodep); break;
    case ULitTag:
        node = cloneULitNode(cstate, (ULitNode *)nodep); break;
    case FLitTag:
        node = cloneFLitNode(cstate, (FLitNode *)nodep); break;
    case StringLitTag:
        node = cloneSLitNode((SLitNode *)nodep); break;

    case BreakTag:
        node = cloneBreakNode(cstate, (BreakRetNode *)nodep); break;
    case ContinueTag:
        node = cloneContinueNode(cstate, (BreakRetNode *)nodep); break;
    case FieldDclTag:
        node = cloneFieldDclNode(cstate, (FieldDclNode *)nodep); break;
    case AliasDclTag:
        node = cloneAliasDclNode(cstate, (AliasDclNode *)nodep); break;
    case FnDclTag:
        node = cloneFnDclNode(cstate, (FnDclNode *)nodep); break;
    case ReturnTag:
        node = cloneReturnNode(cstate, (BreakRetNode *)nodep); break;
    case VarDclTag:
        node = cloneVarDclNode(cstate, (VarDclNode *)nodep); break;
    case ConstDclTag:
        node = cloneConstDclNode(cstate, (ConstDclNode *)nodep); break;

    case StructTag:
        node = cloneStructNode(cstate, (StructNode *)nodep); break;
    case TTupleTag:
        node = cloneTupleNode(cstate, (TupleNode *)nodep); break;
    case ArrayLitTag:
    case ArrayTag:
        node = cloneArrayNode(cstate, (ArrayNode *)nodep); break;
    case VectorTag:
        node = cloneVectorNode(cstate, (VectorNode *)nodep); break;
    case FnSigTag:
        node = cloneFnSigNode(cstate, (FnSigNode *)nodep); break;
    case PtrTag:
        node = cloneStarNode(cstate, (StarNode *)nodep); break;
    case AllocateTag:
    case BorrowTag:
    case ArrayBorrowTag:
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        node = cloneRefNode(cstate, (RefNode *)nodep); break;
    // A number type is one declaration for the whole program (stdNbrInit), and
    // being that node is what makes it the same type (itypeIsSame). It stands
    // in a tree itself only where the compiler built the type -- a string
    // literal's 'Array[u8, n]' -- and a copy would be another type: an instance
    // whose argument held it would never be found in its generic's memo again.
    // Shared, it is not marked as instantiated either.
    case UintNbrTag:
    case IntNbrTag:
    case FloatNbrTag:
        return nodep;

    case MacroDclTag:
        node = cloneMacroDclNode(cstate, (MacroDclNode *)nodep); break;

    case AbsenceTag:
    case UnknownTag:
    case BorrowRegTag:
        node = nodep; break; // Don't clone unclonable node

    case VoidTag:
        node = cloneVoidNode(cstate, (VoidTypeNode *)nodep); break;

    case EnumTag:
        node = nodep; break;

    default:
        // A tag this switch does not list is a gap in the compiler, not a bad
        // program -- but the assert this arm used to be is a no-op under the
        // Release build's /DNDEBUG, so control fell through to the write below
        // with 'node' uninitialized. Terminating is what the assert meant, and it
        // is the only answer that cannot corrupt memory: there is no node to
        // return and no diagnostic that would make the compile's output usable.
        errorExit(ExitError, "Internal error: cloning is not implemented for a node of tag %d", nodep->tag);
    }
    // With nothing instantiating it -- a macro's argument (above) -- a copy keeps
    // what instantiated the original
    node->instnode = cstate->instnode ? cstate->instnode : nodep->instnode;
    return node;
}

// Set the state needed for deep cloning some node
void clonePushState(CloneState *cstate, INode *instnode, INode *selftype, uint32_t scope, Nodes *parms, Nodes *args) {
    cstate->instnode = instnode;
    cstate->selftype = selftype;
    cstate->selfparm = NULL;
    cstate->srcsite = NULL;
    cstate->structshell = NULL;
    cstate->absent = NULL;
    cstate->late = NULL;
    cstate->latepairs = NULL;
    cstate->scope = scope;
    cstate->modinst = 0;
    cstate->enrichfix = NULL;
    cstate->parms = parms;
    cstate->args = args;
    cstate->waitbodies = 0;
    nametblHookPush();

    if (parms) {
        // Hook in named arguments for parms
        INode **parmp = &nodesGet(parms, 0);
        INode **argsp;
        uint32_t cnt;
        for (nodesFor(args, cnt, argsp)) {
            nametblHookNode(((GenVarDclNode *)*parmp++)->namesym, (INode*)*argsp);
        }
    }
}

// Release the acquired state
void clonePopState() {
    nametblHookPop();
}

// -------
// cloneDclFix is needed by already-name-resolved nameuse nodes during cloning.
// It re-points the cloned nameuse node to the comparably cloned dcl node.
// This requires a LIFO stack that is built when cloning each named dcl node,
// capturing a mapping from some original dcl node to its cloned copy.
// Because blocks introduce local names, push and pop preserve and restores the stack's high-water point,
// minimizing linear search throughput.

// By being LIFO, this should be impervious to cloning within cloning.
// -------

// The clone dclnode map stack
CloneDclMap *cloneDclMap = NULL;

// High-water mark on clone dcl map stack, position of next entry
uint32_t cloneDclPos = 0;

// Current max number of entries in dclnode map stack, triggering growth if exceeded
uint32_t cloneDclSize = 0;

// Preserve high-water position in the dcl stack
uint32_t cloneDclPush() {
    return cloneDclPos;
}

// Restore high-water position in the dcl stack
void cloneDclPop(uint32_t pos) {
    cloneDclPos = pos;
}

// The mapping at a position cloneDclPush returned, and those after it
CloneDclMap *cloneDclEntry(uint32_t pos) {
    return &cloneDclMap[pos];
}

// Remember a mapping of a declaration node between the original and a copy
void cloneDclSetMap(INode *orig, INode *clone) {
    if (cloneDclSize <= cloneDclPos) {
        if (cloneDclSize == 0) {
            cloneDclSize = 1024;
            cloneDclMap = memAllocBlk(cloneDclSize * sizeof(CloneDclMap));
        }
        else {
            cloneDclSize <<= 1;
            CloneDclMap *oldmap = cloneDclMap;
            cloneDclMap = memAllocBlk(cloneDclSize * sizeof(CloneDclMap));
            memcpy(cloneDclMap, oldmap, cloneDclPos * sizeof(CloneDclMap));
        }
    }
    CloneDclMap *map = &cloneDclMap[cloneDclPos++];
    map->original = orig;
    map->clone = clone;
}

// Return the new pointer to the cloned dcl node, given a pointer to the original dclnode
INode *cloneDclFix(INode *orig) {
    // Search for dcl node backwards in LIFO order
    for (uint32_t pos = cloneDclPos; pos > 0; ) {
        CloneDclMap *map = &cloneDclMap[--pos];
        // Found: return cloned copy of the dcl node
        if (map->original == orig)
            return map->clone;
    }
    return orig;
}
