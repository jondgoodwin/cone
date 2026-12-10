/** Handling for size-of nodes
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "../ir.h"

#include <stdio.h>

// Create a new sizeof node
SizeofNode *newSizeofNode() {
    SizeofNode *node;
    newNode(node, SizeofNode, SizeofTag);
    node->vtype = (INode*)usizeType;
    node->what = SizeofSize;
    node->field = NULL;
    return node;
}

// Clone sizeof
INode *cloneSizeofNode(CloneState *cstate, SizeofNode *node) {
    SizeofNode *newnode;
    newnode = memAllocBlk(sizeof(SizeofNode));
    memcpy(newnode, node, sizeof(SizeofNode));
    newnode->type = cloneNode(cstate, node->type);
    return (INode *)newnode;
}

// Serialize sizeof
void sizeofPrint(SizeofNode *node) {
    inodeFprint(node->what == SizeofAlign ? "(alignof, " : node->what == SizeofOffset ? "(offsetof, " : "(sizeof, ");
    inodePrintNode(node->type);
    if (node->what == SizeofOffset)
        inodeFprint(", %s", &node->field->namesym->namestr);
    inodeFprint(")");
}

// Name resolution of sizeof node
void sizeofNameRes(NameResState *pstate, SizeofNode *node) {
    inodeNameRes(pstate, &node->type);
}

// Type check sizeof node
void sizeofTypeCheck(TypeCheckState *pstate, SizeofNode *node) {
    if (itypeTypeCheck(pstate, &node->type) == 0)
        return;
    if (node->what == SizeofSize || node->what == SizeofAlign) {
        char what[200];
        char name[128];
        name[0] = '\0';
        itypeSpellCat(name, sizeof(name), node->type, 0);
        snprintf(what, sizeof(what), "%s(%s)", node->what == SizeofSize ? "#size" : "#align", name);
        sizeofLayoutRefused((INode*)node, node->type, what);
    }
}

int sizeofLayoutRefused(INode *errnode, INode *type, const char *what) {
    if (!isTypeNode(type) || !structLayoutUnsettled(type))
        return 0;
    INode *root = NULL;
    char *cause = itypeNoSizeCause(type, &root);
    char name[128];
    name[0] = '\0';
    itypeSpellCat(name, sizeof(name), type, 0);
    // A field's default asking is not a by-value cycle: nothing holds the type it asks about
    // by value because of the question. Name the default instead
    char asker[192];
    if (cause != NULL && fieldDclDefaultAsking(asker, sizeof(asker))) {
        errorMsgNode(errnode, ErrorMetaLayout,
            "'%s' asks about the layout of '%s' while that layout is still being settled, which would answer by the order the declarations happen to be laid out in: %s asks %s while %s's layout is in flight. Give the field a value that doesn't ask, or hold the type through a reference.",
            what, name, asker, what, name);
        return 1;
    }
    errorMsgNode(errnode, ErrorMetaLayout,
        "'%s' asks about the layout of '%s' while that layout is still being settled, which would answer by the order the declarations happen to be laid out in%s%s%s%s.",
        what, name, cause ? ": " : "", cause ? name : "", cause ? " " : "", cause ? cause : "");
    return 1;
}

int sizeofConstRefused(INode *node, const char *where) {
    if (node == NULL || node->tag != SizeofTag)
        return 0;
    SizeofNode *size = (SizeofNode*)node;
    errorMsgNode(node, ErrorMetaLayoutConst,
        "%s is the code generator's constant, which the front end has not worked out, so it cannot be %s yet. Use it in an expression the program runs, or write the number.",
        size->what == SizeofAlign ? "A type's alignment ('#align' or 'mem.alignof')"
            : size->what == SizeofOffset ? "A field's offset ('#f.offset')" : "A type's size ('#size' or 'mem.sizeof')", where);
    return 1;
}
