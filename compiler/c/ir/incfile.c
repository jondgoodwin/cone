/** Generating a package's include file
 *
 * The include file is the root module's own source, edited: the generator
 * never prints a declaration from the IR, which by now has been desugared and
 * lowered, but copies the author's text and decides, declaration by
 * declaration, whether it goes in whole, goes in cut to an 'extern'
 * declaration, or stays out. The IR decides which; the spans the parser
 * recorded (dclspan.h) say where each piece of text is.
 *
 * - A declaration whose body an importer expands -- inline, generic, a macro,
 *   a trait's default, a generic type -- goes in whole.
 * - One the package's object defines and exports -- dclIsExported, the rule
 *   generation follows too -- goes in as 'extern', its body or value left out.
 * - A type goes in with every field, and its members by the same two rules.
 * - The 'mod' line, the imports and the declarations with no symbol (alias,
 *   const, macro, module trait) go in as written.
 * - An actor goes in as written, public or not, state and bodies too, so what
 *   its state's fields and methods name goes in beside it (incSeedActors).
 * - Everything else stays out, with the comments directly above it.
 *
 * What the root reaches in one of its SUBMODULES goes in a private, pruned
 * nested module block, 'mod sub { ... }', holding only what is reached [Jon 25
 * Sep, Q1]: the submodule's own text, edited by the same rules. The block
 * spells each name after its real owner, as the package's object does, and
 * nobody outside the package can name it.
 *
 * Every comment in the text kept is kept [Jon 25 Sep, Q2].
 *
 * Where the file's lines stop being the source's, a line mark says which line
 * of which of the package's files the next one is (incMarkLines), so that a
 * location in text a program compiles from the file names the package's source.
 *
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "ir.h"
#include "incfile.h"
#include "shapeinfer.h"
#include "../shared/fileio.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

// Where a stretch of a text came from: its 'len' bytes at 'at' are a copy of
// 'lexer''s source at 'src'
typedef struct IncAnchor {
    size_t at;
    size_t len;
    Lexer *lexer;
    char *src;
} IncAnchor;

// A growable text, and where the stretches of it copied from source came from,
// in order
typedef struct IncBuf {
    char *text;
    size_t len;
    size_t avail;
    IncAnchor *anchors;
    uint32_t nanchors;
    uint32_t availanchors;
} IncBuf;

static void incBufPutn(IncBuf *buf, const char *text, size_t n) {
    if (buf->len + n + 1 > buf->avail) {
        size_t avail = buf->avail ? buf->avail : 1024;
        while (avail < buf->len + n + 1)
            avail *= 2;
        char *grown = (char*)memAllocBlk(avail);
        if (buf->len)
            memcpy(grown, buf->text, buf->len);
        buf->text = grown;
        buf->avail = avail;
    }
    if (n)
        memcpy(buf->text + buf->len, text, n);
    buf->len += n;
    buf->text[buf->len] = '\0';
}

static void incBufPuts(IncBuf *buf, const char *text) {
    incBufPutn(buf, text, strlen(text));
}

static void incBufAnchor(IncBuf *buf, size_t at, size_t len, Lexer *lexer, char *src) {
    if (len == 0)
        return;
    if (buf->nanchors == buf->availanchors) {
        buf->availanchors = buf->availanchors ? buf->availanchors * 2 : 64;
        IncAnchor *anchors = (IncAnchor*)memAllocBlk(buf->availanchors * sizeof(IncAnchor));
        if (buf->nanchors)
            memcpy(anchors, buf->anchors, buf->nanchors * sizeof(IncAnchor));
        buf->anchors = anchors;
    }
    IncAnchor *anchor = &buf->anchors[buf->nanchors++];
    anchor->at = at;
    anchor->len = len;
    anchor->lexer = lexer;
    anchor->src = src;
}

// Put 'n' bytes of 'lexer''s source, from 'src'. A CRLF line end is copied as
// LF, so the file is the same whichever line ends the source has (the lexer
// takes the two alike, and counts the line on the LF). Each stretch between
// dropped carriage returns is anchored on its own, since the copy is no longer
// the source's bytes end to end
static void incBufPutSrc(IncBuf *buf, Lexer *lexer, char *src, size_t n) {
    char *end = src + n;
    char *start = src;
    for (char *p = src; p + 1 < end; ++p) {
        if (p[0] == '\r' && p[1] == '\n') {
            incBufAnchor(buf, buf->len, p - start, lexer, start);
            incBufPutn(buf, start, p - start);
            start = p + 1;
        }
    }
    incBufAnchor(buf, buf->len, end - start, lexer, start);
    incBufPutn(buf, start, end - start);
}

// Put the bytes [start, end) of another text, and where they came from
static void incBufPutBuf(IncBuf *buf, IncBuf *from, size_t start, size_t end) {
    size_t base = buf->len;
    for (uint32_t i = 0; i < from->nanchors; ++i) {
        IncAnchor *anchor = &from->anchors[i];
        size_t s = anchor->at > start ? anchor->at : start;
        size_t e = anchor->at + anchor->len < end ? anchor->at + anchor->len : end;
        if (s < e)
            incBufAnchor(buf, base + (s - start), e - s, anchor->lexer, anchor->src + (s - anchor->at));
    }
    incBufPutn(buf, from->text ? from->text + start : "", end - start);
}

// A map from a node to what the generator knows of it, open addressing on
// the node's address
typedef struct IncMap {
    void **keys;
    void **vals;
    size_t avail;
    size_t used;
} IncMap;

static size_t incHash(void *key, size_t avail) {
    size_t h = (size_t)key;
    h ^= h >> 17;
    h *= 0x9E3779B1u;
    return (h ^ (h >> 13)) & (avail - 1);
}

static size_t incMapIndex(IncMap *map, void *key) {
    size_t i = incHash(key, map->avail);
    while (map->keys[i] != NULL && map->keys[i] != key)
        i = (i + 1) & (map->avail - 1);
    return i;
}

static void *incMapGet(IncMap *map, void *key) {
    if (map->avail == 0 || key == NULL)
        return NULL;
    size_t i = incMapIndex(map, key);
    return map->keys[i] ? map->vals[i] : NULL;
}

static void incMapPut(IncMap *map, void *key, void *val) {
    if ((map->used + 1) * 2 > map->avail) {
        void **oldkeys = map->keys, **oldvals = map->vals;
        size_t oldavail = map->avail;
        map->avail = oldavail ? oldavail * 2 : 64;
        map->keys = (void**)memAllocBlk(map->avail * sizeof(void*));
        map->vals = (void**)memAllocBlk(map->avail * sizeof(void*));
        memset(map->keys, 0, map->avail * sizeof(void*));
        memset(map->vals, 0, map->avail * sizeof(void*));
        for (size_t i = 0; i < oldavail; ++i) {
            if (oldkeys[i]) {
                size_t j = incMapIndex(map, oldkeys[i]);
                map->keys[j] = oldkeys[i];
                map->vals[j] = oldvals[i];
            }
        }
    }
    size_t i = incMapIndex(map, key);
    if (map->keys[i] == NULL) {
        map->keys[i] = key;
        ++map->used;
    }
    map->vals[i] = val;
}

// One module of the package: the root, or one of its submodules at any depth
typedef struct IncMod {
    ModuleNode *mod;
    struct IncMod *parent;  // NULL for the root
    int emitted;            // Its text is in the file: the root, or a submodule's block
    DclSpan *header;        // Its first file's last header statement: its 'mod' line or an import
    IncBuf moved;           // The imports of its later files, moved up into that header
} IncMod;

// Where a declaration of the package is written
typedef struct IncDcl {
    IncMod *m;              // Its module
    StructNode *type;       // The type whose braces declare it, at the top; NULL at module level
    DclSpan *span;
} IncDcl;

// One change to one file's text: [from, to) is replaced by 'text', or removed
// where 'text' is NULL; an insertion has 'from' and 'to' the same. The
// replacement may begin with 'srclen' bytes of the source at 'src', which are
// put before 'text'. 'blocks' inserts the moved imports and the nested module
// blocks of that module
typedef struct IncEdit {
    Lexer *lexer;
    char *from;
    char *to;
    char *src;
    size_t srclen;
    char *text;
    IncMod *blocks;
    uint32_t seq;
} IncEdit;

typedef struct IncGen {
    ModuleNode *root;
    ModuleNode *core;       // Its types are written bare: every module folds core in
    IncMod **mods;          // The root first, then its submodules in the program's module order
    uint32_t nmods;
    IncMap dcls;            // Each declaration of the package with a span -> its IncDcl
    IncMap arenaheld;       // The types the package allocates into an arena that the file marks (incSeedArena)
    IncMap wanted;          // What goes in beyond the root's own rules: every type the file
                            // declares, each submodule declaration, an alias reached
    IncEdit *edits;
    uint32_t nedits, availedits;
    int probing;            // Walking only to learn whether a type reaches a submodule
    int probehit;
    int failed;
    StructNode *ownrec;     // The type being edited, if the file records '@ownkept' of it: each method cut to 'extern' then says '@ownreshapes' (incRecordHeld)
} IncGen;

static IncEdit *incEdit(IncGen *g, Lexer *lexer, char *from, char *to, char *text) {
    if (g->nedits == g->availedits) {
        g->availedits = g->availedits ? g->availedits * 2 : 64;
        IncEdit *edits = (IncEdit*)memAllocBlk(g->availedits * sizeof(IncEdit));
        if (g->nedits)
            memcpy(edits, g->edits, g->nedits * sizeof(IncEdit));
        g->edits = edits;
    }
    IncEdit *edit = &g->edits[g->nedits];
    edit->lexer = lexer;
    edit->from = from;
    edit->to = to;
    edit->src = NULL;
    edit->srclen = 0;
    edit->text = text;
    edit->blocks = NULL;
    edit->seq = g->nedits++;
    return edit;
}

static int incWanted(IncGen *g, INode *node) {
    return incMapGet(&g->wanted, node) != NULL;
}

// ---- Reading the text around a declaration ----------------------------------

static int incIsBlank(char c) {
    return c == ' ' || c == '\t' || c == '\r';
}

static int incIsIdent(char c) {
    return c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (unsigned char)c >= 0x80;
}

// Past a block comment's end, from just inside its '/*': they nest
static char *incSkipBlockComment(char *p, char *limit) {
    int nest = 1;
    while (p < limit && *p && nest) {
        if (p[0] == '*' && p[1] == '/') {
            --nest;
            p += 2;
        }
        else if (p[0] == '/' && p[1] == '*') {
            ++nest;
            p += 2;
        }
        else
            ++p;
    }
    return p;
}

// Where the comments directly above a declaration begin: those after the last
// blank line, each starting a line of its own. 'floor' is where the text that
// could hold them starts -- the end of the statement before, or of a type's
// header -- and 'start' is the declaration's first token. Returns 'start' where
// no comment is attached to it
static char *incLeadingComment(char *filestart, char *floor, char *start) {
    char *cand = NULL;
    int atline = 1;     // only whitespace since the last line end
    for (char *q = floor; q > filestart; --q) {
        if (q[-1] == '\n')
            break;
        if (!incIsBlank(q[-1])) {
            atline = 0;
            break;
        }
    }
    char *p = floor;
    while (p < start) {
        char c = *p;
        if (c == '\n') {
            if (atline)
                cand = NULL;    // a blank line parts what is above it from the declaration
            atline = 1;
            ++p;
        }
        else if (incIsBlank(c))
            ++p;
        else if (c == '/' && (p[1] == '/' || p[1] == '*')) {
            // A comment after code on its line belongs to that code
            if (!atline)
                cand = NULL;
            else if (cand == NULL)
                cand = p;
            if (p[1] == '/') {
                while (p < start && *p != '\n')
                    ++p;
            }
            else
                p = incSkipBlockComment(p + 2, start);
            atline = 0;
        }
        else {
            // Code: a type's header, or a statement sharing the line
            cand = NULL;
            atline = 0;
            if (c == '"') {
                ++p;
                while (p < start && *p != '"') {
                    if (*p == '\\' && p + 1 < start)
                        ++p;
                    ++p;
                }
            }
            ++p;
        }
    }
    return cand ? cand : start;
}

// The blank line directly above the line 'at' begins, where there is one
static char *incBlankAbove(char *filestart, char *at) {
    if (at <= filestart)
        return NULL;
    char *q = at - 1;
    while (q > filestart && incIsBlank(q[-1]))
        --q;
    return q == filestart || q[-1] == '\n' ? q : NULL;
}

// Where the declarations left out whole lines at a time directly above 'at'
// begin: 'at' where none ends there
static char *incDeletedAbove(IncGen *g, Lexer *lexer, char *at) {
    for (uint32_t e = g->nedits; e-- > 0;) {
        IncEdit *edit = &g->edits[e];
        if (edit->lexer == lexer && edit->to == at && edit->from < at
            && edit->text == NULL && edit->blocks == NULL
            && (edit->from == lexer->source || edit->from[-1] == '\n')) {
            at = edit->from;
            e = g->nedits;
        }
    }
    return at;
}

// Leave a declaration out: its text, the comments directly above it, and a
// comment after it on its last line. Where it has its lines to itself, the
// whole lines go, and one blank line after them where one is above them too, so
// that what is left keeps its spacing
static void incDelete(IncGen *g, DclSpan *span, char *floor) {
    char *filestart = span->lexer->source;
    char *from = incLeadingComment(filestart, floor, span->start);
    char *to = span->end;

    char *linefrom = from;
    while (linefrom > floor && incIsBlank(linefrom[-1]))
        --linefrom;
    int ownsline = linefrom == filestart || linefrom[-1] == '\n';
    char *lineto = to;
    while (incIsBlank(*lineto))
        ++lineto;
    if (lineto[0] == '/' && lineto[1] == '/') {
        while (*lineto && *lineto != '\n')
            ++lineto;
    }
    if (ownsline && (*lineto == '\n' || *lineto == '\0')) {
        from = linefrom;
        to = *lineto == '\n' ? lineto + 1 : lineto;
        // The blank line above, where there is one: [above, from)
        char *above = incBlankAbove(filestart, from);
        char *next = to;
        while (incIsBlank(*next))
            ++next;
        if (above && *next == '\n')
            to = next + 1;
        // Nor a blank line left above the brace closing a type. Where the
        // declarations directly above were left out too, the one just above
        // took that blank line with it, as the blank line after it: what is
        // left runs on from above them, so the blank line to take is the one
        // above them, and this deletion then covers theirs
        else if (above && *next == '}') {
            char *top = incDeletedAbove(g, span->lexer, from);
            if (top != from)
                above = incBlankAbove(filestart, top);
            if (above)
                from = above;
        }
    }
    // Sharing its line with other code, it goes with the space before it
    else
        from = linefrom;
    incEdit(g, span->lexer, from, to, NULL);
}

// ---- The package's modules --------------------------------------------------

// The package module a module is, or NULL where it is not one of the package's:
// core, another package's include file. An instance of a generic module is its
// generic's, whose block holds its whole text
static IncMod *incModOf(IncGen *g, ModuleNode *mod) {
    if (mod && mod->generic)
        mod = mod->generic;
    for (uint32_t i = 0; i < g->nmods; ++i) {
        if (g->mods[i]->mod == mod)
            return g->mods[i];
    }
    return NULL;
}

// Is 'mod' 'anc' or inside it, at any depth?
static int incWithin(ModuleNode *mod, ModuleNode *anc) {
    while (mod) {
        if (mod == anc)
            return 1;
        mod = mod->dclinfo.owner ? dclInfoGetModule(mod->dclinfo.owner) : NULL;
    }
    return 0;
}

// Record where each declaration of a type's braces is written, against the
// type at the top: a variant's members are its enum's
static void incMapType(IncGen *g, IncMod *m, StructNode *top, StructNode *strnode) {
    DclSpans *spans = strnode->spans;
    for (uint32_t i = 0; spans && i < spans->count; ++i) {
        DclSpan *span = spans->items[i];
        if (span->node == NULL || span->kind != SpanDcl)
            continue;
        IncDcl *dcl = (IncDcl*)memAllocBlk(sizeof(IncDcl));
        dcl->m = m;
        dcl->type = top;
        dcl->span = span;
        incMapPut(&g->dcls, span->node, dcl);
        if (span->node->tag == StructTag)
            incMapType(g, m, top, (StructNode*)span->node);
    }
}

// Record where each declaration of a module is written
static void incMapModule(IncGen *g, IncMod *m) {
    DclSpans *spans = m->mod->spans;
    for (uint32_t i = 0; spans && i < spans->count; ++i) {
        DclSpan *span = spans->items[i];
        DclSpans *items = NULL;
        if (span->kind == SpanExternBlock)
            items = span->members;
        else if (span->kind != SpanDcl || span->node == NULL)
            continue;
        for (uint32_t j = 0; j < (items ? items->count : 1); ++j) {
            DclSpan *one = items ? items->items[j] : span;
            if (one->node == NULL)
                continue;
            IncDcl *dcl = (IncDcl*)memAllocBlk(sizeof(IncDcl));
            dcl->m = m;
            dcl->type = NULL;
            dcl->span = one;
            incMapPut(&g->dcls, one->node, dcl);
            if (one->node->tag == StructTag)
                incMapType(g, m, (StructNode*)one->node, (StructNode*)one->node);
        }
    }
}

// ---- Writing an inferred type -----------------------------------------------

// A module's name as a declaration of 'inmod' reaches it: bare from inside it,
// a path down to one of its own submodules, a sister's name, another package's
// name. Returns 0 for a module 'inmod' does not reach by name
static int incModuleRef(IncGen *g, IncBuf *buf, ModuleNode *mod, ModuleNode *inmod) {
    if (mod == inmod || mod == g->core)
        return 1;
    if (incModOf(g, mod) == NULL) {
        // Another package's module, reached through the name its import binds
        if (mod->dclinfo.owner != NULL)
            return 0;
        incBufPuts(buf, &mod->namesym->namestr);
        incBufPuts(buf, ".");
        return 1;
    }
    ModuleNode *parent = mod->dclinfo.owner ? dclInfoGetModule(mod->dclinfo.owner) : NULL;
    if (parent == NULL)
        return 0;
    // A sister, which 'inmod' imported to name it
    ModuleNode *inparent = inmod->dclinfo.owner ? dclInfoGetModule(inmod->dclinfo.owner) : NULL;
    if (parent == inparent) {
        incBufPuts(buf, &mod->namesym->namestr);
        incBufPuts(buf, ".");
        return 1;
    }
    // One of 'inmod''s own, or of a sister's, at any depth, by the path down
    if (parent != inmod && !incModuleRef(g, buf, parent, inmod))
        return 0;
    incBufPuts(buf, &mod->namesym->namestr);
    incBufPuts(buf, ".");
    return 1;
}

// Write a type as Cone spells it inside module 'inmod', for a global whose type
// was inferred from its value [Jon 25 Sep, Q6]. A global's value is a literal,
// so its type is a number, a struct (an instance of a generic one included) or
// an array of either. Returns 0 for a type this does not spell
static int incTypeText(IncGen *g, IncBuf *buf, INode *type, ModuleNode *inmod) {
    if (type == NULL)
        return 0;
    if (isNameUseNode(type)) {
        INode *dcl = nameUseGetDcl((NameUseNode*)type);
        return dcl ? incTypeText(g, buf, dcl, inmod) : 0;
    }
    switch (type->tag) {
    case IntNbrTag:
    case UintNbrTag:
    case FloatNbrTag:
        incBufPuts(buf, &((NbrNode*)type)->namesym->namestr);
        return 1;
    case StructTag: {
        StructNode *strnode = (StructNode*)type;
        ModuleNode *mod = dclInfoGetModule(type);
        if (mod == NULL || mod->generic != NULL)
            return 0;
        if (!incModuleRef(g, buf, mod, inmod))
            return 0;
        // A variant is reached through its enum
        INode *owner = strnode->dclinfo.owner;
        if (owner && owner->tag == StructTag) {
            incBufPuts(buf, &((StructNode*)owner)->namesym->namestr);
            incBufPuts(buf, ".");
        }
        incBufPuts(buf, &strnode->namesym->namestr);
        Nodes *args = itypeInstanceTypeArgs(type);
        if (args) {
            incBufPuts(buf, "[");
            INode **nodesp;
            uint32_t cnt;
            int first = 1;
            for (nodesFor(args, cnt, nodesp)) {
                if (!first)
                    incBufPuts(buf, ", ");
                first = 0;
                if (!incTypeText(g, buf, *nodesp, inmod))
                    return 0;
            }
            incBufPuts(buf, "]");
        }
        return 1;
    }
    // 'Array[f32, 3]', a nested array with its sizes together, outermost
    // first, 'Array[f32, 2, 3]', which is the same type
    case ArrayTag: {
        INode *elem = type;
        while (elem->tag == ArrayTag) {
            ArrayNode *array = (ArrayNode*)elem;
            if (array->dimens->used != 1 || array->elems->used != 1
                || nodesGet(array->dimens, 0)->tag != ULitTag)
                return 0;
            elem = nodesGet(array->elems, 0);
        }
        incBufPuts(buf, "Array[");
        if (!incTypeText(g, buf, elem, inmod))
            return 0;
        for (INode *dim = type; dim != elem; dim = nodesGet(((ArrayNode*)dim)->elems, 0)) {
            char dimtext[32];
            snprintf(dimtext, sizeof(dimtext), ", %llu",
                (unsigned long long)((ULitNode*)nodesGet(((ArrayNode*)dim)->dimens, 0))->uintlit);
            incBufPuts(buf, dimtext);
        }
        incBufPuts(buf, "]");
        return 1;
    }
    // 'Vector[f32, 4]'
    case VectorTag: {
        char lanetext[32];
        if (nodesGet(((VectorNode*)type)->dimens, 0)->tag != ULitTag)
            return 0;
        incBufPuts(buf, "Vector[");
        if (!incTypeText(g, buf, vectorElemType(type), inmod))
            return 0;
        snprintf(lanetext, sizeof(lanetext), ", %llu]", (unsigned long long)vectorLanes(type));
        incBufPuts(buf, lanetext);
        return 1;
    }
    default:
        return 0;
    }
}

// ---- What the include file needs --------------------------------------------
//
// The root's own declarations go in by the rules above. What they reach in the
// package -- a type an included signature, field or global names; what a body
// the file copies whole names (exportReachesOf); what a 'pub use' re-exports --
// is WANTED, and a wanted declaration of a submodule puts that submodule's
// block in the file, with everything the declaration reaches in turn.

static void incWalkType(IncGen *g, INode *type);
static void incNeed(IncGen *g, StructNode *strnode);
static void incWant(IncGen *g, INode *node);
static void incEmit(IncGen *g, IncMod *m);

// Want what a declaration the file holds reaches (exportReachesOf): everything
// a body it copies whole names, and what a parameter's default value names,
// which an importer evaluates where it calls -- a function, global or type, a
// macro, alias or const, in whichever of the package's modules
static void incFollow(IncGen *g, INode *from) {
    Nodes *reached = exportReachesOf(from);
    if (reached == NULL)
        return;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(reached, cnt, nodesp))
        incWant(g, *nodesp);
}

// Want the declaration a binding stands for, and an alias on the way to it:
// a fold's alias is followed to its target
static void incWantChain(IncGen *g, INode *node) {
    while (node) {
        if (isNameUseNode(node))
            node = ((NameUseNode*)node)->dclnode;
        else if (node->tag == AliasDclTag) {
            if ((node->flags & FlagTypeAlias) && incMapGet(&g->dcls, node)) {
                incWant(g, node);
                return;
            }
            node = ((AliasDclNode*)node)->target;
        }
        else
            break;
    }
    if (node)
        incWant(g, node);
}

// Want each name a fold clause lists
static void incWantItems(IncGen *g, FoldClause *fold) {
    if (fold == NULL || fold->star)
        return;
    INode **itemp;
    uint32_t cnt;
    for (nodesFor(fold->items, cnt, itemp))
        incWantChain(g, *itemp);
}

// Want every public name of a module a star clause folds: a 'pub use' of a
// submodule makes each one a public name of the package
static void incWantAll(IncGen *g, ModuleNode *src, FoldClause *fold) {
    Namespace *ns = &src->namespace;
    namespaceFor(ns) {
        NameNode *nn = &ns->namenodes[__i];
        if (nn->name == NULL || nn->node == NULL)
            continue;
        if (nn->name == selfTypeName || nn->name == anonName || nn->name == finalName
            || nn->name == cloneName || nn->name == src->namesym || foldExcluded(fold, nn->name))
            continue;
        if (inodeIsPrivate(nn->node))
            continue;
        incWantChain(g, nn->node);
    }
}

// A type an included declaration names. One of the root's goes in, with what
// its own fields and signatures name; one of a submodule's goes in that
// submodule's block; one of another package's is that package's include file's
// to declare
static void incReachStruct(IncGen *g, StructNode *strnode) {
    // A variant is declared by its enum, and an instance by its generic
    StructNode *top = strnode;
    while (top->dclinfo.owner && top->dclinfo.owner->tag == StructTag)
        top = (StructNode*)top->dclinfo.owner;
    Nodes *args = itypeInstanceTypeArgs((INode*)top);
    if (args) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(args, cnt, nodesp))
            incWalkType(g, *nodesp);
        ModuleNode *mod = dclInfoGetModule((INode*)top);
        INode *generic = mod ? namespaceFind(&mod->namespace, top->namesym) : NULL;
        if (generic == NULL || generic->tag != StructTag)
            return;
        top = (StructNode*)generic;
    }
    IncMod *m = incModOf(g, dclInfoGetModule((INode*)top));
    if (m == NULL)
        return;
    if (g->probing) {
        if (!incWanted(g, (INode*)top))
            g->probehit = 1;
        return;
    }
    incNeed(g, top);
}

// Walk a type expression for the types it names
static void incWalkType(IncGen *g, INode *type) {
    if (type == NULL)
        return;
    if (isNameUseNode(type)) {
        INode *dcl = ((NameUseNode*)type)->dclnode;
        if (dcl)
            incWalkType(g, dcl);
        return;
    }
    INode **nodesp;
    uint32_t cnt;
    switch (type->tag) {
    case StructTag:
        // A callable trait is no declaration: what the signature names is reached
        if (((StructNode*)type)->callsig)
            incWalkType(g, (INode*)((StructNode*)type)->callsig);
        else
            incReachStruct(g, (StructNode*)type);
        break;
    case AliasDclTag:
        // An alias of the package goes in, and with it what it names
        if ((type->flags & FlagTypeAlias) && !g->probing && incMapGet(&g->dcls, type))
            incWant(g, type);
        else
            incWalkType(g, ((AliasDclNode*)type)->target);
        break;
    case RefTag:
    case ArrayRefTag:
    case VirtRefTag:
        incWalkType(g, ((RefNode*)type)->vtexp);
        break;
    case PtrTag:
        incWalkType(g, ((StarNode*)type)->vtexp);
        break;
    case ArrayTag:
        for (nodesFor(((ArrayNode*)type)->elems, cnt, nodesp)) {
            if (isTypeNode(*nodesp))
                incWalkType(g, *nodesp);
        }
        break;
    case VectorTag:
        break;      // its lanes are a number type
    case TTupleTag:
        for (nodesFor(((TupleNode*)type)->elems, cnt, nodesp))
            incWalkType(g, *nodesp);
        break;
    case FnSigTag:
        for (nodesFor(((FnSigNode*)type)->parms, cnt, nodesp))
            incWalkType(g, ((VarDclNode*)*nodesp)->vtype);
        incWalkType(g, ((FnSigNode*)type)->rettype);
        break;
    case FnCallTag:
        // A generic type's instance, named and not yet lowered
        incWalkType(g, ((FnCallNode*)type)->objfn);
        if (((FnCallNode*)type)->args) {
            for (nodesFor(((FnCallNode*)type)->args, cnt, nodesp))
                incWalkType(g, *nodesp);
        }
        break;
    default:
        break;
    }
}

// Whether a member's body travels in the include file: any body an importer
// expands, and the whole-enum methods of a generic enum, which fnDclIsExpanded
// leaves out as one function in one place. An instance of a generic enum is made,
// and its methods defined, by every object that uses it, so no object's symbol
// is there to call: the importer needs the body, as it does for a generic struct.
static int incMemberFnCarried(INode *fn, StructNode *type) {
    return fnDclIsExpanded((FnDclNode*)fn, (INode*)type)
        || (type->genericinfo && (type->flags & TraitType) && structIsWholeEnumMethod(fn));
}

// Whether a member function of an included type goes in: whole where its body
// travels, and as 'extern' where the object exports it or it is the type's
// 'final' or 'clone', which say what a value of the type does when dropped or
// copied wherever it is
static int incMemberFnWanted(IncGen *g, StructNode *type, INode *fn) {
    return incMemberFnCarried(fn, type)
        || fnIsTypeLifecycle(fn) || dclIsExported(g->root, fn);
}

static int incMemberVarWanted(IncGen *g, StructNode *type, INode *var) {
    return type->genericinfo != NULL || dclIsExported(g->root, var);
}

// Walk what an included type names: its bases, its fields, the signatures of
// the members that go in with it, what the bodies it carries whole name, and
// an enum's variants. The type is marked DclIncluded first: an importer holds
// its values, so the object exports its public methods (dclIsExported), and
// that decides which members go in
static void incWalkStruct(IncGen *g, StructNode *strnode) {
    strnode->dclinfo.facts |= DclIncluded;
    incWalkType(g, strnode->basetrait);
    incWalkType(g, strnode->extendsbase);
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&strnode->fields, cnt, nodesp)) {
        if (!((*nodesp)->flags & IsTagField))
            incWalkType(g, ((FieldDclNode*)*nodesp)->vtype);
    }
    if (strnode->condis) {
        for (nodesFor(strnode->condis, cnt, nodesp))
            incWalkType(g, ((FieldDclNode*)*nodesp)->vtype);
    }
    if (strnode->siblings) {
        for (nodesFor(strnode->siblings, cnt, nodesp))
            incWalkType(g, ((FieldDclNode*)*nodesp)->vtype);
    }
    for (nodelistFor(&strnode->nodelist, cnt, nodesp)) {
        INode *member = *nodesp;
        if (member->tag == FnDclTag && incMemberFnWanted(g, strnode, member)) {
            incWalkType(g, ((FnDclNode*)member)->vtype);
            incFollow(g, member);
        }
        else if (member->tag == MacroDclTag)
            incFollow(g, member);
        else if (member->tag == VarDclTag && incMemberVarWanted(g, strnode, member))
            incWalkType(g, ((VarDclNode*)member)->vtype);
    }
    if ((strnode->flags & EnumType) && strnode->derived) {
        for (nodesFor(strnode->derived, cnt, nodesp))
            incWalkStruct(g, (StructNode*)*nodesp);
    }
}

// The file holds each actor of a module whole, its state's fields and method
// bodies too, whether the actor is public or not: so what those name goes in
// beside it, a private type among them. An actor trait likewise, whose
// behaviours' parameter and returned types go in beside it
static void incSeedActors(IncGen *g, ModuleNode *mod) {
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(mod->nodes, cnt, nodesp)) {
        ActorInfo *actor = (*nodesp)->tag == StructTag ? actorOfHandle(*nodesp) : NULL;
        if (actor)
            incWalkStruct(g, actor->state);
        ActorTraitInfo *trait = (*nodesp)->tag == StructTag ? actorTraitOfHandle(*nodesp) : NULL;
        if (trait)
            incWalkStruct(g, trait->body);
    }
}

static void incNeed(IncGen *g, StructNode *strnode) {
    if (incWanted(g, (INode*)strnode))
        return;
    incMapPut(&g->wanted, strnode, strnode);
    IncMod *m = incModOf(g, dclInfoGetModule((INode*)strnode));
    if (m)
        incEmit(g, m);
    incWalkStruct(g, strnode);
}

// A module-trait's members: the signatures, and what the defaults name
static void incWalkModTrait(IncGen *g, ModTraitNode *trait) {
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(trait->nodes, cnt, nodesp)) {
        if ((*nodesp)->tag == FnDclTag) {
            incWalkType(g, ((FnDclNode*)*nodesp)->vtype);
            incFollow(g, *nodesp);
        }
        else if ((*nodesp)->tag == VarDclTag)
            incWalkType(g, ((VarDclNode*)*nodesp)->vtype);
    }
}

// Want a declaration of the package the file must hold, with what it reaches.
// A member of a type brings its type, which decides its members. The root's
// functions, globals, macros and consts go in by the root's own rules; a
// submodule's go in because they are wanted
static void incWant(IncGen *g, INode *node) {
    if (g->probing || node == NULL)
        return;
    IncDcl *dcl = (IncDcl*)incMapGet(&g->dcls, node);
    if (dcl == NULL) {
        // A declaration of an instance of one of the package's generic
        // modules brings the generic's block, which holds its whole text.
        // Anything else is not the package's -- core's, another package's --
        // or a copy with no text of its own
        DclInfo *info = inodeGetDclInfo(node);
        ModuleNode *mod = info && info->owner ? dclInfoGetModule(node) : NULL;
        IncMod *m = mod && mod->generic ? incModOf(g, mod) : NULL;
        if (m)
            incEmit(g, m);
        return;
    }
    if (dcl->type) {
        incNeed(g, dcl->type);
        return;
    }
    if (node->tag == StructTag) {
        incNeed(g, (StructNode*)node);
        return;
    }
    if (incWanted(g, node))
        return;
    int isroot = dcl->m->mod == g->root;
    if (isroot && node->tag != AliasDclTag)
        return;
    incMapPut(&g->wanted, node, node);
    incEmit(g, dcl->m);
    switch (node->tag) {
    case FnDclTag:
        incWalkType(g, ((FnDclNode*)node)->vtype);
        incFollow(g, node);
        break;
    case VarDclTag:
        incWalkType(g, ((VarDclNode*)node)->vtype);
        break;
    case AliasDclTag:
        if (node->flags & FlagTypeAlias)
            incWalkType(g, ((AliasDclNode*)node)->target);
        break;
    case MacroDclTag:
        incFollow(g, node);
        break;
    case ModTraitTag:
        incWalkModTrait(g, (ModTraitNode*)node);
        break;
    default:
        break;
    }
}

// Whether a module-level type goes in of its own: it is public, or a body an
// importer expands names it or one of its variants
static int incTypeReached(StructNode *strnode) {
    if (!(strnode->dclinfo.facts & DclPrivate) || (strnode->dclinfo.facts & DclExpandReached))
        return 1;
    if ((strnode->flags & EnumType) && strnode->derived) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(strnode->derived, cnt, nodesp)) {
            if (((StructNode*)*nodesp)->dclinfo.facts & DclExpandReached)
                return 1;
        }
    }
    return 0;
}

// The enum or submodule a standalone 'use' names, as a declaration
static INode *incUseSource(ModUseNode *use) {
    INode *source = use->source;
    if (source && isNameUseNode(source)) {
        INode *dcl = nameUseGetDcl((NameUseNode*)source);
        if (dcl)
            return aliasDclResolve(dcl);
    }
    return NULL;
}

// What a module's standalone 'use' needs in the file. A 'pub use' at the root
// makes names public names of the package, so what it re-exports goes in: an
// enum, or every name it folds from a submodule. A list names what it folds,
// so each of those goes in wherever the 'use' is kept
static void incSeedUse(IncGen *g, IncMod *m, ModUseNode *use) {
    INode *source = incUseSource(use);
    int ispub = use->fold->ispub && m->mod == g->root;
    if (use->modfold) {
        IncMod *src = incModOf(g, use->modfold->module);
        if (src == NULL)
            return;
        incWantItems(g, use->fold);
        if (ispub) {
            incEmit(g, src);
            if (use->fold->star)
                incWantAll(g, src->mod, use->fold);
        }
    }
    else if (ispub && source && source->tag == StructTag)
        incReachStruct(g, (StructNode*)source);
}

// Put a submodule's block in the file, and its parent's around it. What its
// own header and 'mod' line name comes with it: a sister it extends, and each
// name an import of a sister lists. A module conforming to a module trait
// keeps every declaration, since the trait decides which it needs
static void incEmit(IncGen *g, IncMod *m) {
    if (m->emitted)
        return;
    m->emitted = 1;
    if (m->parent)
        incEmit(g, m->parent);
    ModuleNode *mod = m->mod;
    if (mod->extends && mod->extends->module) {
        IncMod *base = incModOf(g, mod->extends->module);
        if (base)
            incEmit(g, base);
    }
    DclSpans *spans = mod->spans;

    // A generic module's block is its whole text, since every declaration is
    // instantiated where it is used, and what that text reaches in a sister is
    // not recorded: a sister it imports goes in whole too
    if (mod->genericinfo) {
        for (uint32_t i = 0; spans && i < spans->count; ++i) {
            DclSpan *span = spans->items[i];
            if (span->kind != SpanImport || span->node == NULL)
                continue;
            IncMod *sister = incModOf(g, ((ImportNode*)span->node)->module);
            if (sister == NULL)
                continue;
            incEmit(g, sister);
            DclSpans *sspans = sister->mod->spans;
            for (uint32_t j = 0; sspans && j < sspans->count; ++j) {
                DclSpan *sspan = sspans->items[j];
                if (sspan->kind == SpanDcl)
                    incWant(g, sspan->node);
                else if (sspan->kind == SpanExternBlock) {
                    for (uint32_t k = 0; sspan->members && k < sspan->members->count; ++k)
                        incWant(g, sspan->members->items[k]->node);
                }
            }
        }
        return;
    }
    for (uint32_t i = 0; spans && i < spans->count; ++i) {
        DclSpan *span = spans->items[i];
        if (span->node == NULL)
            continue;
        if (span->kind == SpanImport) {
            ImportNode *import = (ImportNode*)span->node;
            if (import->module && incModOf(g, import->module))
                incWantItems(g, import->fold);
        }
        else if (span->kind == SpanUse)
            incSeedUse(g, m, (ModUseNode*)span->node);
        else if (mod->traitname && m->parent) {
            if (span->kind == SpanDcl)
                incWant(g, span->node);
            else if (span->kind == SpanExternBlock) {
                for (uint32_t j = 0; span->members && j < span->members->count; ++j)
                    incWant(g, span->members->items[j]->node);
            }
        }
    }
    incSeedActors(g, mod);
}

// The root's declarations of one statement: an extern block's items, or the
// statement's own
static void incSeedDcl(IncGen *g, DclSpan *span) {
    INode *node = span->node;
    if (node == NULL)
        return;
    switch (node->tag) {
    case FnDclTag:
        if (dclIsExported(g->root, node)) {
            incWalkType(g, ((FnDclNode*)node)->vtype);
            incFollow(g, node);
        }
        break;
    case VarDclTag:
        if (dclIsExported(g->root, node))
            incWalkType(g, ((VarDclNode*)node)->vtype);
        break;
    case StructTag:
        if (incTypeReached((StructNode*)node))
            incNeed(g, (StructNode*)node);
        break;
    case AliasDclTag:
        if ((node->flags & FlagTypeAlias) && (node->flags & FlagPub))
            incWant(g, node);
        break;
    case MacroDclTag:
        incFollow(g, node);
        break;
    case ModTraitTag:
        incWalkModTrait(g, (ModTraitNode*)node);
        break;
    default:
        break;
    }
}

// A submodule's declarations the program reaches without naming them: its
// 'init' and 'final', which the program's stitched pair calls
static void incSeedLifecycle(IncGen *g, DclSpan *span) {
    INode *node = span->node;
    if (node == NULL)
        return;
    if (node->tag == FnDclTag && (((FnDclNode*)node)->dclinfo.facts & DclLifecycle))
        incWant(g, node);
}

// Work out what goes in: from the root's own declarations, what each reaches,
// transitively, in the root and in its submodules
// The types the package allocates into an arena (shapeinfer.h, shapeArenaNote), whose death runs
// code: a program that imports the package never checks those allocations, and an arena of its
// own dies running the final of each. So each one the package declares goes in the file, private
// ones too, marked '@arenaheld' (incRecordShape) for the importer to record. A generic type goes
// by its body, which the importer instantiates and records itself; an instance (another
// package's or core's) is not spelled here: the file marks, instead, each type the package
// declares that the instance's death walk reaches (the 'Registry' of an allocated
// 'Rc[mut, Registry]'), so the importer's arena death counts the finals that death can run. A
// type declared elsewhere is marked by the file of the package that declares it, which this
// package's file imports
static void incMarkReached(INode *type, void *ctx) {
    IncGen *g = (IncGen *)ctx;
    if (type == NULL || type->tag != StructTag)
        return;
    StructNode *st = (StructNode *)type;
    IncDcl *dcl = (IncDcl *)incMapGet(&g->dcls, type);
    if ((st->flags & TraitType) || st->genericinfo != NULL || dclIsInstance(type)
            || dcl == NULL || (dcl->type && (dcl->type->flags & EnumType)) || !shapeDeathRuns(type))
        return;
    incMapPut(&g->arenaheld, type, type);
    incWant(g, type);
}

static void incSeedArena(IncGen *g) {
    for (uint32_t i = 0; i < shapeArenaCount(); ++i) {
        INode *type = shapeArenaAt(i);
        // A struct the package declares is marked itself (what its fields hold, the importer sees
        // in the file's own text); anything else, a reference like 'Rc[mut, T]' or an instance,
        // by the declared types its death reaches
        if (type && type->tag == StructTag && !dclIsInstance(type))
            incMarkReached(type, g);
        else
            shapeEachReached(type, incMarkReached, g);
    }
}

static void incSelect(IncGen *g) {
    IncMod *root = g->mods[0];
    root->emitted = 1;
    incSeedActors(g, g->root);
    DclSpans *spans = g->root->spans;
    for (uint32_t i = 0; spans && i < spans->count; ++i) {
        DclSpan *span = spans->items[i];
        if (span->kind == SpanExternBlock) {
            for (uint32_t j = 0; span->members && j < span->members->count; ++j)
                incSeedDcl(g, span->members->items[j]);
        }
        else if (span->kind == SpanDcl)
            incSeedDcl(g, span);
        else if (span->kind == SpanUse && span->node)
            incSeedUse(g, root, (ModUseNode*)span->node);
    }
    for (uint32_t k = 1; k < g->nmods; ++k) {
        spans = g->mods[k]->mod->spans;
        for (uint32_t i = 0; spans && i < spans->count; ++i) {
            DclSpan *span = spans->items[i];
            if (span->kind == SpanExternBlock) {
                for (uint32_t j = 0; span->members && j < span->members->count; ++j)
                    incSeedLifecycle(g, span->members->items[j]);
            }
            else if (span->kind == SpanDcl)
                incSeedLifecycle(g, span);
        }
    }
    incSeedArena(g);
}

// ---- Editing the text -------------------------------------------------------

// A function whose body the file leaves out is recorded with what the held walk
// (shapeinfer.c, "A write through, or a death of, a virtual reference held") finds in it,
// for the importer, which cannot read the body: '@heldwrites N' after 'fn', N a bit mask
// (shapeHeldRecord). Only where something is found; the file carries the record version
// (IncFileRecordStamp), so a file with none of these is told from one written before them
static void incRecordHeld(IncGen *g, DclSpan *span, FnDclNode *fn) {
    uint32_t writes = shapeHeldRecord(fn);
    char **rkeys;
    uint32_t nrkeys = shapeReshapeRecord(fn, &rkeys);
    // A method of a type the file records '@ownkept' of, a trait could dispatch to, that reshapes what its
    // type owns (shapeOwnReshapes)
    int ownreshapes = 0;
    if (g->ownrec && fn->genericinfo == NULL && fn->where == NULL && !(fn->flags & FlagInline)
            && fn->vtype && fn->vtype->tag == FnSigTag && ((FnSigNode*)fn->vtype)->parms->used > 0
            && ((VarDclNode*)nodesGet(((FnSigNode*)fn->vtype)->parms, 0))->namesym == selfName)
        ownreshapes = shapeOwnReshapes(fn, g->ownrec);
    if (writes == 0 && nrkeys == 0 && !ownreshapes)
        return;
    // The 'fn' keyword: 'kw' is the declaration's first token, which a qualifier ('trust') may precede
    char *at = span->kw;
    while (at < span->body && !(at[0] == 'f' && at[1] == 'n' && !incIsIdent(at[2]) && (at == span->kw || !incIsIdent(at[-1]))))
        ++at;
    if (at >= span->body) {
        errorMsgNode((INode*)fn,  ErrorIncCheck,
            "The include file declares %s 'extern', without its body, and must record what the held walk finds in it, but the generator cannot find its 'fn' keyword.",
            &inodeGetName((INode*)fn)->namestr);
        g->failed = 1;
        return;
    }
    // ' @heldwrites N' and/or ' @reshapes "T" ...' (the types it reshapes through a global,
    // shapeReshapeRecord), one edit
    size_t size = 48;
    for (uint32_t i = 0; i < nrkeys; ++i)
        size += strlen(rkeys[i]) + 3;
    char *text = (char*)memAllocBlk(size + 16);
    size_t used = 0;
    if (ownreshapes)
        used += snprintf(text + used, size + 16 - used, " @ownreshapes");
    if (writes)
        used += snprintf(text + used, size + 16 - used, " @heldwrites %u", writes);
    if (nrkeys) {
        used += snprintf(text + used, size + 16 - used, " @reshapes");
        for (uint32_t i = 0; i < nrkeys; ++i)
            used += snprintf(text + used, size + 16 - used, " \"%s\"", rkeys[i]);
    }
    incEdit(g, span->lexer, at + 2, at + 2, text);
}

// Declare a definition 'extern' in place of its body or value: 'extern' written
// in before its keyword, and its body -- a function's from its '{', a global's
// value from its '=' -- left out, with what follows the value (a fold clause)
// kept. A global whose type was inferred gets its type written in [Jon 25 Sep, Q6]
static void incCut(IncGen *g, IncMod *m, DclSpan *span) {
    INode *node = span->node;
    Lexer *lexer = span->lexer;
    if (node->tag == VarDclTag && (node->flags & FlagStatic)) {
        // A module's 'static' global is its one copy, which is what any global
        // is until generic modules tell the two apart; 'extern' takes its place
        char *after = span->kw + strlen("static");
        while (incIsBlank(*after))
            ++after;
        incEdit(g, lexer, span->kw, after, "extern ");
    }
    else
        incEdit(g, lexer, span->kw, span->kw, "extern ");
    if (node->tag == FnDclTag && span->body)
        incRecordHeld(g, span, (FnDclNode*)node);
    if (node->tag == VarDclTag && !span->typed) {
        IncBuf type;
        memset(&type, 0, sizeof(type));
        incBufPuts(&type, ": ");
        if (incTypeText(g, &type, ((VarDclNode*)node)->vtype, m->mod))
            incEdit(g, lexer, span->nameend, span->nameend, type.text);
        else {
            errorMsgNode(node, ErrorIncCheck,
                "The include file declares %s 'extern', without its value, so it must write its type, and the generator cannot spell the type inferred from the value. Write the type on the declaration.",
                &inodeGetName(node)->namestr);
            g->failed = 1;
        }
    }
    if (span->body) {
        char *from = span->body;
        while (from > span->kw && (incIsBlank(from[-1]) || from[-1] == '\n'))
            --from;
        if (node->tag == FnDclTag)
            incEdit(g, lexer, from, span->end, ";");
        else
            incEdit(g, lexer, from, span->bodyend, NULL);
    }
}

// A type of the package that the compiler found shape-changing from its methods
// (shapeinfer.h) goes in with 'ShapeChanging' appended to its 'is' list, for the
// importer to read: the methods that show it are not in the file. So does a type
// whose methods the compiler found reshape nothing a caller holds a borrow into
// ('ShapeKeeping', shapeKeepRecordable), for the same reason. A type whose
// source says so already, and a generic one, whose methods travel, are as written
static void incRecordShape(IncGen *g, DclSpan *span) {
    // A type the package allocates into an arena (incSeedArena) is marked: '@arenaheld' after its
    // 'struct' or 'enum' keyword, with its other attributes
    if (incMapGet(&g->arenaheld, span->node)) {
        char *at = span->kw;
        char *limit = span->hdrend ? span->hdrend : span->end;
        while (at < limit && !(((at[0] == 's' && at[1] == 't' && at[2] == 'r' && at[3] == 'u' && at[4] == 'c' && at[5] == 't' && !incIsIdent(at[6]))
                    || (at[0] == 'e' && at[1] == 'n' && at[2] == 'u' && at[3] == 'm' && !incIsIdent(at[4])))
                && (at == span->kw || !incIsIdent(at[-1]))))
            ++at;
        if (at >= limit) {
            errorMsgNode(span->node, ErrorIncCheck,
                "The include file declares %s and must mark it as a type the package allocates into an arena, but the generator cannot find its 'struct' or 'enum' keyword.",
                &inodeGetName(span->node)->namestr);
            g->failed = 1;
        }
        else
            incEdit(g, span->lexer, at + (at[0] == 's' ? 6 : 4), at + (at[0] == 's' ? 6 : 4), " @arenaheld");
    }
    int changing = shapeRecordable((StructNode*)span->node);
    int keeping = shapeKeepRecordable((StructNode*)span->node);
    g->ownrec = NULL;
    if (!changing && !keeping)
        return;
    // Both recorded: an importer behind a trait that lends from its receiver refuses the type unless the
    // file also says, method by method, which reshape what the type owns (shapeOwnKept, incRecordHeld)
    if (changing && keeping && shapeOwnKept((StructNode*)span->node)) {
        char *at = span->kw;
        char *limit = span->hdrend ? span->hdrend : span->end;
        while (at < limit && !(((at[0] == 's' && at[1] == 't' && at[2] == 'r' && at[3] == 'u' && at[4] == 'c' && at[5] == 't' && !incIsIdent(at[6]))
                    || (at[0] == 'e' && at[1] == 'n' && at[2] == 'u' && at[3] == 'm' && !incIsIdent(at[4])))
                && (at == span->kw || !incIsIdent(at[-1]))))
            ++at;
        if (at < limit) {
            incEdit(g, span->lexer, at + (at[0] == 's' ? 6 : 4), at + (at[0] == 's' ? 6 : 4), " @ownkept");
            g->ownrec = (StructNode*)span->node;
        }
    }
    if (span->isend)
        incEdit(g, span->lexer, span->isend, span->isend,
            changing && keeping ? ", ShapeChanging, ShapeKeeping" : changing ? ", ShapeChanging" : ", ShapeKeeping");
    else if (span->hdrend)
        incEdit(g, span->lexer, span->hdrend, span->hdrend,
            changing && keeping ? " is ShapeChanging, ShapeKeeping" : changing ? " is ShapeChanging" : " is ShapeKeeping");
}

// The members of an included type: each whole, cut to 'extern' or left out
static void incEditType(IncGen *g, IncMod *m, StructNode *strnode, char *floor) {
    DclSpans *spans = strnode->spans;
    StructNode *own = g->ownrec;    // set by incRecordShape for this type; a nested type's resets it
    for (uint32_t i = 0; spans && i < spans->count; ++i) {
        DclSpan *span = spans->items[i];
        INode *node = span->node;
        if (node && span->kind == SpanDcl) {
            switch (node->tag) {
            case FnDclTag:
                if (incMemberFnCarried(node, strnode))
                    break;
                if (!incMemberFnWanted(g, strnode, node))
                    incDelete(g, span, floor);
                else if (!(node->flags & FlagExtern)) {
                    g->ownrec = own;
                    incCut(g, m, span);
                }
                break;
            case VarDclTag:
                if (!incMemberVarWanted(g, strnode, node))
                    incDelete(g, span, floor);
                break;
            case StructTag:
                incRecordShape(g, span);
                incEditType(g, m, (StructNode*)node, span->kw);
                break;
            default:
                break;
            }
        }
        floor = span->end;
    }
    g->ownrec = NULL;
}

// A declaration of the root's: whole, cut to 'extern', or left out
static void incEditRootDcl(IncGen *g, IncMod *m, DclSpan *span, char *floor) {
    INode *node = span->node;
    if (node == NULL)
        return;
    switch (node->tag) {
    case FnDclTag:
        if (!dclIsExported(g->root, node))
            incDelete(g, span, floor);
        else if (!(node->flags & FlagExtern) && !fnDclIsExpanded((FnDclNode*)node, NULL))
            incCut(g, m, span);
        break;
    case VarDclTag:
        if (!dclIsExported(g->root, node))
            incDelete(g, span, floor);
        else if (!(node->flags & FlagExtern))
            incCut(g, m, span);
        break;
    case StructTag:
        if (!incWanted(g, node))
            incDelete(g, span, floor);
        else {
            incRecordShape(g, span);
            incEditType(g, m, (StructNode*)node, span->kw);
        }
        break;
    case AliasDclTag:
        // An alias declares no symbol. One goes in unless it is private,
        // nothing the file holds reaches it, and it names a type of the
        // package's that the file leaves out
        if ((node->flags & FlagTypeAlias) && !(node->flags & FlagPub) && !incWanted(g, node)) {
            g->probing = 1;
            g->probehit = 0;
            incWalkType(g, ((AliasDclNode*)node)->target);
            g->probing = 0;
            if (g->probehit)
                incDelete(g, span, floor);
        }
        break;
    default:
        // A const, a macro or a module trait declares no symbol, and each goes
        // in as written
        break;
    }
}

// A declaration of a submodule's: in the block only where wanted, then whole or
// cut to 'extern' by the root's rules
static void incEditSubDcl(IncGen *g, IncMod *m, DclSpan *span, char *floor) {
    INode *node = span->node;
    if (node == NULL)
        return;
    if (!incWanted(g, node)) {
        incDelete(g, span, floor);
        return;
    }
    switch (node->tag) {
    case FnDclTag:
        if (!(node->flags & FlagExtern) && !fnDclIsExpanded((FnDclNode*)node, NULL))
            incCut(g, m, span);
        break;
    case VarDclTag:
        if (!(node->flags & FlagExtern))
            incCut(g, m, span);
        break;
    case StructTag:
        incRecordShape(g, span);
        incEditType(g, m, (StructNode*)node, span->kw);
        break;
    default:
        break;
    }
}

// A standalone 'use': kept where what it names is in the file or is another
// package's, and left out where it names an enum or a submodule the file does
// not hold
static void incEditUse(IncGen *g, DclSpan *span, char *floor) {
    ModUseNode *use = (ModUseNode*)span->node;
    if (use->modfold) {
        IncMod *src = incModOf(g, use->modfold->module);
        if (src && !src->emitted)
            incDelete(g, span, floor);
        return;
    }
    INode *source = incUseSource(use);
    if (source && source->tag == StructTag && incModOf(g, dclInfoGetModule(source))
        && !incWanted(g, source))
        incDelete(g, span, floor);
}

// An import: kept, unless it imports a sister whose block is not in the file
static int incImportKept(IncGen *g, DclSpan *span) {
    ImportNode *import = (ImportNode*)span->node;
    if (import == NULL || import->module == NULL)
        return 1;
    IncMod *im = incModOf(g, import->module);
    return im == NULL || im->emitted;
}

// A submodule's 'mod' line becomes its block's opening: 'mod name {', with its
// '@c', 'extends' and 'is' as written. A block the root holds loses its 'pub',
// since it is private to the package: an importer names nothing through it. A
// block inside another keeps it, since there 'pub' opens it to its parent's
// neighbours, all inside the package, and the root may reach through it as the
// source does. Its default fold goes, which says what an import of it folds,
// and nothing imports it. The opening replaces the 'mod' line: the source's
// text of it, then " {"
static void incBlockOpening(IncGen *g, IncMod *m, DclSpan *span) {
    char *from = m->parent && m->parent->parent ? span->start : span->kw;
    char *to = span->end;
    FoldClause *deffold = m->mod->deffold;
    if (deffold && deffold->at && deffold->at->srcp > from && deffold->at->srcp < to)
        to = deffold->at->srcp;
    else if (to > from && to[-1] == ';')
        --to;
    while (to > from && (incIsBlank(to[-1]) || to[-1] == '\n'))
        --to;
    IncEdit *edit = incEdit(g, span->lexer, span->start, span->end, " {");
    edit->src = from;
    edit->srclen = to - from;
}

// Whether any of a module's submodules has a block in the file
static int incHasBlocks(IncGen *g, IncMod *m) {
    for (uint32_t k = 0; k < g->nmods; ++k) {
        if (g->mods[k]->parent == m && g->mods[k]->emitted)
            return 1;
    }
    return 0;
}

// Edit one module's text, statement by statement. A module's imports are all
// in its first file's header [Jon 23 Sep], and the header is where the
// module's nested blocks go. An import in another file is refused at parse
// (ErrorImportLate), so a compile that reaches here has none; one would be
// moved up into the header
static void incEditModule(IncGen *g, IncMod *m) {
    int isroot = m->mod == g->root;
    int generic = m->mod->genericinfo != NULL;
    DclSpans *spans = m->mod->spans;
    Lexer *first = spans && spans->count ? spans->items[0]->lexer : NULL;
    Lexer *curlex = NULL;
    char *floor = NULL;
    for (uint32_t i = 0; spans && i < spans->count; ++i) {
        DclSpan *span = spans->items[i];
        if (span->lexer != curlex) {
            curlex = span->lexer;
            floor = curlex->source;
        }
        switch (span->kind) {
        case SpanModLine:
            if (curlex == first) {
                m->header = span;
                if (!isroot) {
                    // The block's opening, and a blank line after it goes
                    // unless nested blocks follow it: a separate edit, so that
                    // the header's end, where those go, is not inside either
                    incBlockOpening(g, m, span);
                    int importnext = i + 1 < spans->count && spans->items[i + 1]->kind == SpanImport
                        && spans->items[i + 1]->lexer == curlex;
                    char *p = span->end;
                    while (incIsBlank(*p))
                        ++p;
                    if (*p == '\n' && (importnext || !incHasBlocks(g, m))) {
                        char *q = p + 1;
                        while (incIsBlank(*q))
                            ++q;
                        if (*q == '\n')
                            incEdit(g, curlex, span->end, p + 1, NULL);
                    }
                }
            }
            break;
        case SpanImport:
            if (curlex == first) {
                m->header = span;
                if (!incImportKept(g, span))
                    incDelete(g, span, floor);
            }
            else {
                if (incImportKept(g, span)) {
                    incBufPuts(&m->moved, "\n");
                    incBufPutSrc(&m->moved, span->lexer, span->start, span->end - span->start);
                }
                incDelete(g, span, floor);
            }
            break;
        case SpanUse:
            if (!generic && span->node)
                incEditUse(g, span, floor);
            break;
        case SpanExternBlock: {
            if (generic)
                break;
            uint32_t kept = 0;
            for (uint32_t j = 0; span->members && j < span->members->count; ++j) {
                INode *item = span->members->items[j]->node;
                if (isroot ? dclIsExported(g->root, item) : incWanted(g, item))
                    ++kept;
            }
            if (kept == 0) {
                incDelete(g, span, floor);
                break;
            }
            char *itemfloor = span->kw;
            for (uint32_t j = 0; span->members && j < span->members->count; ++j) {
                DclSpan *item = span->members->items[j];
                if (!(isroot ? dclIsExported(g->root, item->node) : incWanted(g, item->node)))
                    incDelete(g, item, itemfloor);
                itemfloor = item->end;
            }
            break;
        }
        case SpanDcl:
            if (generic)
                break;
            if (isroot)
                incEditRootDcl(g, m, span, floor);
            else
                incEditSubDcl(g, m, span, floor);
            break;
        default:
            break;
        }
        floor = span->end;
    }

    // Where the moved imports and the nested blocks go
    if (m->moved.len || incHasBlocks(g, m)) {
        IncEdit *edit = m->header
            ? incEdit(g, m->header->lexer, m->header->end, m->header->end, NULL)
            : incEdit(g, first, first->source, first->source, NULL);
        edit->blocks = m;
    }
}

// ---- The file ---------------------------------------------------------------

// A '#if' chain is resolved where it is parsed (parsemeta.c), for the facts the
// package was built with, so the file keeps the branch taken and leaves out the
// rest: an importer built with other facts would read another branch than the
// one the package's object holds. A cut that has its lines to itself takes them
static void incEditCuts(IncGen *g) {
    uint32_t count;
    DclCut *cuts = dclCuts(&count);
    for (uint32_t i = 0; i < count; ++i) {
        char *from = cuts[i].from, *to = cuts[i].to;
        if (cuts[i].text == NULL) {
            char *filestart = cuts[i].lexer->source;
            char *linefrom = from;
            while (linefrom > filestart && incIsBlank(linefrom[-1]))
                --linefrom;
            char *lineto = to;
            while (incIsBlank(*lineto))
                ++lineto;
            if ((linefrom == filestart || linefrom[-1] == '\n') && (*lineto == '\n' || *lineto == '\0')) {
                from = linefrom;
                to = *lineto == '\n' ? lineto + 1 : lineto;
            }
        }
        incEdit(g, cuts[i].lexer, from, to, cuts[i].text);
    }
}

static int incEditOrder(const void *a, const void *b) {
    const IncEdit *x = (const IncEdit*)a, *y = (const IncEdit*)b;
    if (x->from != y->from)
        return x->from < y->from ? -1 : 1;
    // An insertion goes before what is replaced at the same place
    int xins = x->from == x->to, yins = y->from == y->to;
    if (xins != yins)
        return xins ? -1 : 1;
    return x->seq < y->seq ? -1 : x->seq > y->seq ? 1 : 0;
}

// The files a module's statements are written in, in the order parsed. 'files'
// has room for one per statement
static uint32_t incFiles(DclSpans *spans, Lexer **files) {
    uint32_t nfiles = 0;
    for (uint32_t i = 0; spans && i < spans->count; ++i) {
        Lexer *lexer = spans->items[i]->lexer;
        uint32_t j;
        for (j = 0; j < nfiles; ++j) {
            if (files[j] == lexer)
                break;
        }
        if (j == nfiles)
            files[nfiles++] = lexer;
    }
    return nfiles;
}

static void incAssemble(IncGen *g, IncMod *m, IncBuf *out);

// A module's moved imports, then the block of each of its submodules the file
// holds, in the program's module order: a sister a block imports is ahead of it
static void incPutBlocks(IncGen *g, IncMod *m, IncBuf *out) {
    incBufPutBuf(out, &m->moved, 0, m->moved.len);
    for (uint32_t k = 0; k < g->nmods; ++k) {
        IncMod *child = g->mods[k];
        if (child->parent != m || !child->emitted)
            continue;
        IncBuf text;
        memset(&text, 0, sizeof(text));
        incAssemble(g, child, &text);
        size_t start = 0;
        size_t end = text.len;
        while (start < end && (incIsBlank(text.text[start]) || text.text[start] == '\n'))
            ++start;
        while (end > start && (incIsBlank(text.text[end - 1]) || text.text[end - 1] == '\n'))
            --end;
        incBufPuts(out, "\n\n");
        incBufPutBuf(out, &text, start, end);
        incBufPuts(out, "\n}");
    }
}

// A module's text, its edits made, its files one after another
static void incAssemble(IncGen *g, IncMod *m, IncBuf *out) {
    DclSpans *spans = m->mod->spans;
    Lexer **files = (Lexer**)memAllocBlk((spans ? spans->count : 0) * sizeof(Lexer*) + sizeof(Lexer*));
    uint32_t nfiles = incFiles(spans, files);
    for (uint32_t f = 0; f < nfiles; ++f) {
        Lexer *lexer = files[f];
        if (f > 0 && out->len > 0) {
            if (out->text[out->len - 1] != '\n')
                incBufPuts(out, "\n");
            if (out->len < 2 || out->text[out->len - 2] != '\n')
                incBufPuts(out, "\n");
        }
        char *p = lexer->source;
        for (uint32_t e = 0; e < g->nedits; ++e) {
            IncEdit *edit = &g->edits[e];
            if (edit->lexer != lexer || edit->from < p)
                continue;
            incBufPutSrc(out, lexer, p, edit->from - p);
            if (edit->src)
                incBufPutSrc(out, lexer, edit->src, edit->srclen);
            if (edit->text)
                incBufPuts(out, edit->text);
            if (edit->blocks)
                incPutBlocks(g, edit->blocks, out);
            p = edit->to;
        }
        incBufPutSrc(out, lexer, p, strlen(p));
    }
    // A module with setups and no 'init' of its own was given one that runs them
    // (modSetupBuild), which no source text declares: the program's stitched init
    // calls it by symbol, so the file declares it
    ModuleNode *mod = m->mod;
    if (mod->setups && mod->initfn && !mod->generic && !mod->genericinfo
        && namespaceFind(&mod->namespace, initName) == NULL) {
        if (out->len > 0 && out->text[out->len - 1] != '\n')
            incBufPuts(out, "\n");
        incBufPuts(out, "\nextern fn @initpure init();\n");
    }
}

// The banner: that the file is generated, from what, and not to be edited
// [Jon 25 Sep, Q2 and Q3]. Its first words are what marks the file as
// generated where it is read (incFileIsGenerated)
static void incBanner(IncBuf *out, ModuleNode *root, Lexer **files, uint32_t nfiles) {
    char *name = &root->namesym->namestr;
    incBufPuts(out, IncFileBanner);
    incBufPuts(out, name);
    incBufPuts(out, ", from ");
    for (uint32_t i = 0; i < nfiles; ++i) {
        if (i > 0)
            incBufPuts(out, i + 1 == nfiles ? " and " : ", ");
        char *url = files[i]->url ? files[i]->url : "?";
        incBufPuts(out, url + fileFolder(url));
    }
    incBufPuts(out, ".\n// A program importing ");
    incBufPuts(out, name);
    incBufPuts(out, " compiles against this file in place of that source.\n// Do not edit it: change ");
    incBufPuts(out, name);
    incBufPuts(out, "'s source and compile ");
    incBufPuts(out, name);
    incBufPuts(out, " again.\n");
    incBufPuts(out, IncFileRecordStamp);
    incBufPuts(out, "\n\n");
}

// ---- Line marks -------------------------------------------------------------
//
// A location in the include file -- a compile error in a body an importer
// expands, a panic's 'srcFile()' and 'srcLine()', a check the compiler inserts
// there -- names the package's source file and line, not the include file's.
// The file's lines stop being one source file's where the banner ends, where
// text is left out, where one file follows another and where a block begins, so
// a line mark goes before each line that is not the line the reader would take
// it to be, naming the file and line it is (LexLineMark). The importer's lexer
// reads each (lexLineMark). A line whose text is all the generator's -- a
// block's closing brace, a blank line between blocks -- needs none.

// Which line of its file a byte of source is on, counting on from the last one
// asked about where that is before it
typedef struct IncLineAt {
    Lexer *lexer;
    char *p;
    uint32_t line;
} IncLineAt;

static uint32_t incLineOf(IncLineAt *cache, Lexer *lexer, char *p) {
    if (cache->lexer != lexer || cache->p > p) {
        cache->lexer = lexer;
        cache->p = lexer->source;
        cache->line = 1;
    }
    for (char *q = cache->p; q < p; ++q) {
        if (*q == '\n')
            ++cache->line;
    }
    cache->p = p;
    return cache->line;
}

// Whether the text is inside a string literal or a block comment at a line's
// end, where a line mark cannot go. A character literal's quote opens nothing
typedef struct IncScan {
    int instring;
    int comments;   // nested block comments open
} IncScan;

static void incScanLine(IncScan *scan, char *p, char *end) {
    while (p < end) {
        if (scan->instring) {
            if (*p == '\\' && p + 1 < end)
                p += 2;
            else if (*p++ == '"')
                scan->instring = 0;
        }
        else if (p[0] == '/' && p + 1 < end && p[1] == '*') {
            ++scan->comments;
            p += 2;
        }
        else if (scan->comments) {
            if (p[0] == '*' && p + 1 < end && p[1] == '/') {
                --scan->comments;
                p += 2;
            }
            else
                ++p;
        }
        else if (p[0] == '/' && p + 1 < end && p[1] == '/')
            return;
        else if (*p == '"') {
            scan->instring = 1;
            ++p;
        }
        else if (*p == '\'' && p + 2 < end && p[1] != '\\' && p[2] == '\'')
            p += 3;
        else if (*p == '\'' && p + 3 < end && p[1] == '\\' && p[3] == '\'')
            p += 4;
        else
            ++p;
    }
}

// The name a line mark gives a file of the package: its path from the root's
// folder, which is its name alone for a file beside the root's, with '/'
// between folders, so that the file is the same wherever the package is built
static char *incMarkName(Lexer *lexer, char *rooturl) {
    char *url = lexer->url ? lexer->url : "";
    size_t folder = rooturl ? fileFolder(rooturl) : 0;
    char *name = folder && strncmp(url, rooturl, folder) == 0 ? url + folder : url + fileFolder(url);
    char *copy = memAllocStr(name, strlen(name));
    for (char *p = copy; *p; ++p) {
        if (*p == '\\')
            *p = '/';
    }
    return copy;
}

// The text with a line mark before each line whose file or line the reader
// would take wrongly
static void incMarkLines(IncBuf *in, IncBuf *out, char *rooturl) {
    IncLineAt cache;
    memset(&cache, 0, sizeof(cache));
    IncScan scan;
    memset(&scan, 0, sizeof(scan));
    Lexer *file = NULL;     // The file the reader takes the line to be of: NULL, the include file's own
    uint32_t line = 1;      // And which line of it
    char *lastname = NULL;
    Lexer *lastnamed = NULL;
    uint32_t a = 0;
    size_t pos = 0;
    while (pos < in->len) {
        size_t eol = pos;
        while (eol < in->len && in->text[eol] != '\n')
            ++eol;

        // The line's first byte copied from source says which line it is
        while (a < in->nanchors && in->anchors[a].at + in->anchors[a].len <= pos)
            ++a;
        IncAnchor *anchor = a < in->nanchors ? &in->anchors[a] : NULL;
        size_t at = anchor && anchor->at > pos ? anchor->at : pos;
        if (anchor && at < eol && !scan.instring && !scan.comments) {
            uint32_t srcline = incLineOf(&cache, anchor->lexer, anchor->src + (at - anchor->at));
            if (anchor->lexer != file || srcline != line) {
                if (anchor->lexer != lastnamed) {
                    lastnamed = anchor->lexer;
                    lastname = incMarkName(anchor->lexer, rooturl);
                }
                char number[16];
                snprintf(number, sizeof(number), "%u", srcline);
                incBufPuts(out, LexLineMark);
                incBufPuts(out, number);
                incBufPuts(out, " \"");
                incBufPuts(out, lastname);
                incBufPuts(out, "\"\n");
                file = anchor->lexer;
                line = srcline;
            }
        }
        incScanLine(&scan, in->text + pos, in->text + eol);
        incBufPutn(out, in->text + pos, eol < in->len ? eol + 1 - pos : eol - pos);
        ++line;
        pos = eol + 1;
    }
}

// Whether a file's text is a generated include file: it opens with the banner
int incFileIsGenerated(char *text) {
    if (text == NULL)
        return 0;
    if ((unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        text += 3;
    return strncmp(text, IncFileBanner, strlen(IncFileBanner)) == 0;
}

// Whether a generated include file carries the record version this compiler writes and
// reads (IncFileRecordStamp): a line of its banner, which is the comment lines it opens with
int incFileRecordCurrent(char *text) {
    if (text == NULL)
        return 0;
    if ((unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        text += 3;
    size_t stamplen = strlen(IncFileRecordStamp);
    while (text[0] == '/' && text[1] == '/') {
        if (strncmp(text, IncFileRecordStamp, stamplen) == 0)
            return 1;
        while (*text && *text != '\n')
            ++text;
        if (*text == '\n')
            ++text;
    }
    return 0;
}

// ---- The instances the package uses -----------------------------------------
//
// A generic module's instance is made where it is named, so a program that never
// names an instance a package uses would never build it, and the stitched init
// and final (pgmInstanceOrder, genlInit) would have no place for it. The file
// records each such instance in a private function at its end,
// 'fn __uses() { g[i64]; }': a module is no type to alias, and no declaration
// names an instance but a body. The program's compile checks the body, so it
// builds the instance, from the generic's include file, and places it. An
// instance is recorded when the
// package's own root text names it: not one made inside another instance's body
// (the program makes that one with the instance), and not one made by text the
// package includes from elsewhere.

// Spell a type argument the file can name bare: a number type. Anything else
// has no spelling here
static int incSpellArg(INode *arg, IncBuf *out) {
    INode *type = itypeGetTypeDcl(arg);
    if (type == NULL)
        return 0;
    switch (type->tag) {
    case IntNbrTag: case UintNbrTag: case FloatNbrTag:
    {
        Name *name = inodeGetName(type);
        if (name == NULL)
            return 0;
        incBufPuts(out, &name->namestr);
        return 1;
    }
    default:
        return 0;
    }
}

// Whether the root's own text wrote 'node'
static int incWrittenByRoot(ModuleNode *root, INode *node) {
    DclSpans *spans = root->spans;
    for (uint32_t i = 0; spans && i < spans->count; ++i) {
        if (spans->items[i]->lexer == node->lexer)
            return 1;
    }
    return 0;
}

// Whether a generic module declares an 'init' or a 'final': an instance of it
// has setup the program must run, which an unrecorded instance would lose
static int incGenericHasSetup(ModuleNode *inst) {
    if (inst->initfn || inst->finalfn)
        return 1;
    INode *init = namespaceFind(&inst->generic->namespace, initName);
    INode *final = namespaceFind(&inst->generic->namespace, finalName);
    return (init && init->tag == FnDclTag) || (final && final->tag == FnDclTag);
}

// Whether a package's submodule's own text wrote 'node'
static int incWrittenBySubmodule(IncGen *g, INode *node) {
    for (uint32_t k = 1; k < g->nmods; ++k) {
        DclSpans *spans = g->mods[k]->mod->spans;
        for (uint32_t i = 0; spans && i < spans->count; ++i) {
            if (spans->items[i]->lexer == node->lexer)
                return 1;
        }
    }
    return 0;
}

static void incInstanceUses(IncGen *g, IncBuf *out) {
    Nodes *instances = modInstanceList();
    if (instances == NULL)
        return;
    INode **nodesp;
    uint32_t cnt;
    uint32_t nbr = 0;
    IncBuf body, notes;
    memset(&body, 0, sizeof(body));
    memset(&notes, 0, sizeof(notes));
    for (nodesFor(instances, cnt, nodesp)) {
        ModuleNode *inst = (ModuleNode*)*nodesp;
        if (inst->generic == NULL || inst->generic->genericinfo == NULL
            || inst->instnode == NULL || inst->instnode->tag != FnCallTag)
            continue;
        FnCallNode *call = (FnCallNode*)inst->instnode;
        if (incWithin(inst->generic, g->root))
            continue;
        if (!incWrittenByRoot(g->root, (INode*)call)) {
            // Made in a submodule's file: the root cannot spell it, so its setup
            // would never run. Made inside another instance's body, or by text
            // included from elsewhere, it is in no submodule's file
            if (incWrittenBySubmodule(g, (INode*)call) && incGenericHasSetup(inst)) {
                errorMsgNode((INode*)call, ErrorInstanceUnrecorded,
                    "The include file cannot record this instance of generic module '%s', made in a submodule's file, so its 'init' and 'final' would never run in a program that does not name it itself. Make the instance in the package's root file.",
                    &inst->generic->namesym->namestr);
                g->failed = 1;
            }
            continue;
        }
        IncBuf line;
        memset(&line, 0, sizeof(line));
        size_t spelled = line.len;
        int ok = call->objfn && call->objfn->tag == NameUseTag;
        if (ok)
            incBufPuts(&line, &((NameUseNode*)call->objfn)->namesym->namestr);
        incBufPuts(&line, "[");
        INode **argp;
        uint32_t argcnt;
        for (nodesFor(call->args, argcnt, argp)) {
            if (argcnt != call->args->used)
                incBufPuts(&line, ", ");
            ok = ok && incSpellArg(*argp, &line);
        }
        incBufPuts(&line, "];\n");
        if (ok) {
            incBufPuts(&body, "  ");
            incBufPutBuf(&body, &line, 0, line.len);
            ++nbr;
        }
        else if (incGenericHasSetup(inst)) {
            errorMsgNode((INode*)call, ErrorInstanceUnrecorded,
                "The include file cannot spell this instance of generic module '%s' (its arguments are not number types, or its name is qualified), so its 'init' and 'final' would never run in a program that does not name it itself. Use a bare generic name with number-type arguments.",
                &inst->generic->namesym->namestr);
            g->failed = 1;
        }
        else {
            incBufPuts(&notes, "// Not recorded, since it has no spelling here: ");
            incBufPutBuf(&notes, &line, spelled, line.len);
        }
    }
    if (nbr == 0 && notes.len == 0)
        return;
    incBufPuts(out, "\n");
    incBufPutBuf(out, &notes, 0, notes.len);
    if (nbr) {
        incBufPuts(out, "fn __uses() {\n");
        incBufPutBuf(out, &body, 0, body.len);
        incBufPuts(out, "}\n");
    }
}

// Generate the include file of the program's root module
char *incFileGenerate(ProgramNode *pgm, size_t *lenp) {
    IncGen gen;
    memset(&gen, 0, sizeof(gen));
    IncGen *g = &gen;
    g->root = (ModuleNode*)nodesGet(pgm->modules, 0);
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(g->root->imports, cnt, nodesp)) {
        if (((ImportNode*)*nodesp)->iscore)
            g->core = ((ImportNode*)*nodesp)->module;
    }
    if (g->core == NULL)
        g->core = g->root;  // compiling core itself

    // The package's modules: the root, then its submodules in the program's
    // module order, where each module follows what it depends on
    Nodes *order = pgm->initorder && pgm->initorder->used ? pgm->initorder : pgm->modules;
    g->mods = (IncMod**)memAllocBlk((order->used + 1) * sizeof(IncMod*));
    IncMod *rootm = (IncMod*)memAllocBlk(sizeof(IncMod));
    memset(rootm, 0, sizeof(IncMod));
    rootm->mod = g->root;
    g->mods[g->nmods++] = rootm;
    if (g->root->genericinfo == NULL) {
        for (nodesFor(order, cnt, nodesp)) {
            ModuleNode *mod = (ModuleNode*)*nodesp;
            if (mod == g->root || mod->tag != ModuleTag || mod->generic || !incWithin(mod, g->root))
                continue;
            IncMod *m = (IncMod*)memAllocBlk(sizeof(IncMod));
            memset(m, 0, sizeof(IncMod));
            m->mod = mod;
            g->mods[g->nmods++] = m;
        }
        for (uint32_t k = 1; k < g->nmods; ++k)
            g->mods[k]->parent = incModOf(g, dclInfoGetModule(g->mods[k]->mod->dclinfo.owner));
        for (uint32_t k = 0; k < g->nmods; ++k)
            incMapModule(g, g->mods[k]);

        // A generic module's every declaration is instantiated where it is
        // used, so its include file is its source, whole
        incSelect(g);
    }
    else
        rootm->emitted = 1;

    for (uint32_t k = 0; k < g->nmods; ++k) {
        if (g->mods[k]->emitted)
            incEditModule(g, g->mods[k]);
    }
    if (g->failed)
        return NULL;

    // The '#if' chains are resolved: what a chain leaves out, the file leaves out
    incEditCuts(g);

    // The banner, then the root's text with its edits made, its submodules'
    // blocks inside it
    qsort(g->edits, g->nedits, sizeof(IncEdit), incEditOrder);
    DclSpans *spans = g->root->spans;
    Lexer **files = (Lexer**)memAllocBlk((spans ? spans->count : 0) * sizeof(Lexer*) + sizeof(Lexer*));
    uint32_t nfiles = incFiles(spans, files);
    IncBuf text;
    memset(&text, 0, sizeof(text));
    incBanner(&text, g->root, files, nfiles);
    incAssemble(g, rootm, &text);
    if (g->root->genericinfo == NULL)
        incInstanceUses(g, &text);
    IncBuf out;
    memset(&out, 0, sizeof(out));
    incMarkLines(&text, &out, nfiles ? files[0]->url : NULL);
    *lenp = out.len;
    return out.text;
}
