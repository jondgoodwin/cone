/** Declaration spans: where each declaration sits in its source text
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "ir.h"
#include "../shared/fileio.h"

#include <stdio.h>
#include <string.h>
#include <ctype.h>

// Append a span to the list '*listp' points to, making the list if it is NULL
DclSpan *dclSpanAdd(DclSpans **listp, INode *node, Lexer *lexer, char *start, char *kw, char *end, uint16_t kind) {
    DclSpans *list = *listp;
    if (list == NULL) {
        list = (DclSpans*)memAllocBlk(sizeof(DclSpans));
        list->items = NULL;
        list->count = list->avail = 0;
        *listp = list;
    }
    if (list->count == list->avail) {
        list->avail = list->avail ? list->avail * 2 : 16;
        DclSpan **items = (DclSpan**)memAllocBlk(list->avail * sizeof(DclSpan*));
        for (uint32_t i = 0; i < list->count; ++i)
            items[i] = list->items[i];
        list->items = items;
    }
    DclSpan *span = (DclSpan*)memAllocBlk(sizeof(DclSpan));
    span->node = node;
    span->lexer = lexer;
    span->start = start;
    span->kw = kw;
    span->body = span->bodyend = span->nameend = NULL;
    span->hdrend = span->isend = NULL;
    span->end = end;
    span->kind = kind;
    span->typed = 0;
    span->members = NULL;
    span->doc = span->docend = NULL;
    if (kind != SpanOther && start && lexer)
        lexCmtRunAbove(lexer, start, &span->doc, &span->docend);
    list->items[list->count++] = span;
    return span;
}

static DclCut *cuts = NULL;
static uint32_t ncuts = 0, availcuts = 0;

void dclCutAdd(Lexer *lexer, char *from, char *to, char *text) {
    if (ncuts == availcuts) {
        availcuts = availcuts ? availcuts * 2 : 64;
        DclCut *grown = (DclCut*)memAllocBlk(availcuts * sizeof(DclCut));
        if (ncuts)
            memcpy(grown, cuts, ncuts * sizeof(DclCut));
        cuts = grown;
    }
    cuts[ncuts].lexer = lexer;
    cuts[ncuts].from = from;
    cuts[ncuts].to = to;
    cuts[ncuts].text = text;
    ++ncuts;
}

DclCut *dclCuts(uint32_t *count) {
    *count = ncuts;
    return cuts;
}

// The 1-based line and column of a position in a span's file
void dclSpanLineCol(Lexer *lexer, char *pos, uint32_t *line, uint32_t *col) {
    uint32_t ln = 1;
    char *linep = lexer->source;
    for (char *p = lexer->source; p < pos && *p; ++p) {
        if (*p == '\n') {
            ++ln;
            linep = p + 1;
        }
    }
    *line = ln;
    *col = (uint32_t)(pos - linep) + 1;
}

static void dclSpanPrintPos(Lexer *lexer, char *label, char *pos) {
    if (pos == NULL)
        return;
    uint32_t line, col;
    dclSpanLineCol(lexer, pos, &line, &col);
    printf("  %s %u:%u", label, line, col);
}

// What a span covers, as a word and a name
static void dclSpanPrintWhat(DclSpan *span) {
    INode *node = span->node;
    switch (span->kind) {
    case SpanModLine: printf("mod"); return;
    case SpanImport:
        printf("import");
        if (node && ((ImportNode*)node)->module && ((ImportNode*)node)->module->namesym)
            printf(" %s", &((ImportNode*)node)->module->namesym->namestr);
        return;
    case SpanUse: printf("use"); return;
    case SpanExternBlock: printf("extern-block"); return;
    case SpanActor:
    case SpanActorTrait:
        printf("%s", span->kind == SpanActor ? "actor" : "actor-trait");
        if (node)
            printf(" %s", &inodeGetName(node)->namestr);
        return;
    case SpanOther: printf("other"); return;
    default: break;
    }
    if (node == NULL) {
        printf("member");
        return;
    }
    char *word;
    switch (node->tag) {
    case FnDclTag: word = "fn"; break;
    case VarDclTag: word = "global"; break;
    case FieldDclTag: word = "field"; break;   // an 'is' list's placeholders have no span
    case StructTag: word = (node->flags & EnumType) ? "enum" : (node->flags & TraitType) ? "trait" : "struct"; break;
    case AliasDclTag: word = "alias"; break;
    case ConstDclTag: word = "const"; break;
    case MacroDclTag: word = "macro"; break;
    case ModTraitTag: word = "mod-trait"; break;
    default: word = "node"; break;
    }
    Name *name = inodeGetName(node);
    if (name && name != anonName)
        printf("%s %s", word, &name->namestr);
    else
        printf("%s", word);
}

static void dclSpanPrintList(DclSpans *list, int depth) {
    if (list == NULL)
        return;
    for (uint32_t i = 0; i < list->count; ++i) {
        DclSpan *span = list->items[i];
        uint32_t line, col;
        dclSpanLineCol(span->lexer, span->start, &line, &col);
        char *url = span->lexer->url ? span->lexer->url : "";
        char *base = url + fileFolder(url);
        printf("%*s%s:%u:%u ", depth * 2, "", base, line, col);
        dclSpanPrintWhat(span);
        dclSpanPrintPos(span->lexer, "kw", span->kw);
        dclSpanPrintPos(span->lexer, "body", span->body);
        dclSpanPrintPos(span->lexer, "bodyend", span->bodyend);
        if (span->node && span->node->tag == VarDclTag) {
            dclSpanPrintPos(span->lexer, "nameend", span->nameend);
            printf("  %s", span->typed ? "typed" : "inferred");
        }
        dclSpanPrintPos(span->lexer, "end", span->end);
        if (span->doc) {
            printf("  doc \"");
            for (char *p = span->doc; p < span->docend; ++p) {
                if (*p == '\n')
                    printf("\\n");
                else if (*p == '"' || *p == '\\')
                    printf("\\%c", *p);
                else if (*p != '\r')
                    putchar(*p);
            }
            printf("\"");
        }
        printf("\n");
        dclSpanPrintList(span->members, depth + 1);
        // An actor's handle is generated text: its members as written are above
        if (span->node && span->node->tag == StructTag
            && span->kind != SpanActor && span->kind != SpanActorTrait)
            dclSpanPrintList(((StructNode*)span->node)->spans, depth + 1);
        if (span->node && span->node->tag == ModTraitTag)
            dclSpanPrintList(((ModTraitNode*)span->node)->spans, depth + 1);
    }
}

// Print each span of a module to stdout, and each member span of its types
void dclSpanPrintModule(ModuleNode *mod) {
    printf("spans of module %s\n", mod->namesym ? &mod->namesym->namestr : "?");
    dclSpanPrintList(mod->spans, 1);
}

// ---- conec --docs: one JSON document of the files compiled (compiler/c/doc/phases/docs.md) ----

static void docJsonStr(const char *s, size_t len) {
    putchar('"');
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\')
            printf("\\%c", c);
        else if (c == '\n')
            printf("\\n");
        else if (c == '\t')
            printf("\\t");
        else if (c == '\r')
            ;
        else if (c < 0x20)
            printf("\\u%04x", c);
        else
            putchar(c);
    }
    putchar('"');
}

// Print a doc run as a JSON string with the markers stripped: on each line the leading
// white space, the three marker characters and one space after them
static void docJsonRun(char *beg, char *end, int first) {
    if (!first)
        printf("\\n\\n");
    char *p = beg;
    int firstline = 1;
    while (p < end) {
        char *eol = p;
        while (eol < end && *eol != '\n')
            ++eol;
        char *q = p;
        while (q < eol && (*q == ' ' || *q == '\t'))
            ++q;
        if (eol - q >= 3)
            q += 3;
        if (q < eol && *q == ' ')
            ++q;
        char *e = eol;
        while (e > q && (e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'))
            --e;
        if (!firstline)
            printf("\\n");
        firstline = 0;
        // docJsonStr, without its quotes
        for (char *c = q; c < e; ++c) {
            unsigned char ch = (unsigned char)*c;
            if (ch == '"' || ch == '\\')
                printf("\\%c", ch);
            else if (ch == '\t')
                printf("\\t");
            else if (ch < 0x20)
                printf("\\u%04x", ch);
            else
                putchar(ch);
        }
        p = eol + 1;
    }
}

static void docJsonSig(char *beg, char *end) {
    putchar('"');
    int space = 0;
    for (char *p = beg; p < end; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            space = 1;
            continue;
        }
        if (space && p != beg)
            putchar(' ');
        space = 0;
        if (c == '"' || c == '\\')
            printf("\\%c", c);
        else if (c < 0x20)
            printf("\\u%04x", c);
        else
            putchar(c);
    }
    putchar('"');
}

static char *docKindWord(DclSpan *span, int inEnum) {
    if (span->kind == SpanActor)
        return "actor";
    if (span->kind == SpanActorTrait)
        return "actor-trait";
    INode *node = span->node;
    switch (node->tag) {
    case FnDclTag: return "fn";
    case VarDclTag: return "global";
    case FieldDclTag: return inEnum ? "variant" : "field";
    case StructTag: return (node->flags & EnumType) ? "enum" : (node->flags & TraitType) ? "trait" : "struct";
    case AliasDclTag: return "alias";
    case ConstDclTag: return "const";
    case MacroDclTag: return "macro";
    case ModTraitTag: return "mod-trait";
    default: return NULL;
    }
}

static int docFirst;
static int docPublicOnly;

static void docPrintItems(DclSpans *list, char *modpath, char *parentpath, int inEnum, int depth);

// What an item's span is, its kind word and its name; the word is NULL for a span that is no item.
// A variant of an enum has no node, but a span of its own: its first identifier is the variant
static char *docWhat(DclSpan *span, int inEnum, char *namebuf, size_t size) {
    if (span->node == NULL) {
        if (!inEnum || span->kind != SpanMember || span->start == NULL)
            return NULL;
        size_t n = 0;
        for (char *p = span->start; p < span->end && n + 1 < size
            && (isalnum((unsigned char)*p) || *p == '_'); ++p)
            namebuf[n++] = *p;
        namebuf[n] = '\0';
        return n ? "variant" : NULL;
    }
    char *word = docKindWord(span, inEnum);
    Name *name = inodeGetName(span->node);
    if (word == NULL || name == NULL || name == anonName)
        return NULL;
    snprintf(namebuf, size, "%s", &name->namestr);
    return word;
}

static void docPrintItem(DclSpan *span, char *modpath, char *parentpath, int inEnum, int depth) {
    char namebuf[256];
    char *word = docWhat(span, inEnum, namebuf, sizeof(namebuf));
    if (word == NULL)
        return;
    INode *node = span->node;
    int priv = node ? inodeIsPrivate(node) : 0;
    if (docPublicOnly && priv)
        return;
    char path[1024];
    snprintf(path, sizeof(path), "%s.%s", parentpath ? parentpath : modpath, namebuf);
    // The signature: up to the body for a function or global, the header for a type, else the whole
    char *sigend = span->end;
    if (node == NULL) {
    }
    else if (node->tag == FnDclTag || node->tag == VarDclTag) {
        if (span->body)
            sigend = span->body;
    }
    else if (node->tag == StructTag && span->kind != SpanActor && span->kind != SpanActorTrait) {
        if (span->isend)
            sigend = span->isend;
        else if (span->hdrend)
            sigend = span->hdrend;
    }
    else if (node->tag == MacroDclTag || node->tag == ModTraitTag || span->kind == SpanActor || span->kind == SpanActorTrait) {
        for (char *p = span->start; p < span->end; ++p)
            if (*p == '{') {
                sigend = p;
                break;
            }
    }
    uint32_t line, col;
    dclSpanLineCol(span->lexer, span->start, &line, &col);
    char *url = span->lexer->url ? span->lexer->url : "";
    printf("%s    {\"kind\": \"%s\", \"name\": ", docFirst ? "\n" : ",\n", word);
    docFirst = 0;
    docJsonStr(namebuf, strlen(namebuf));
    printf(", \"path\": ");
    docJsonStr(path, strlen(path));
    printf(", \"visibility\": \"%s\", \"signature\": ", priv ? "private" : "pub");
    docJsonSig(span->start, sigend);
    printf(", \"doc\": \"");
    if (span->doc)
        docJsonRun(span->doc, span->docend, 1);
    printf("\", \"file\": ");
    docJsonStr(url, strlen(url));
    printf(", \"line\": %u, \"members\": [", line);
    // Members are the paths of the items that follow, which name this one as their parent
    DclSpans *members = NULL;
    if (span->kind == SpanActor || span->kind == SpanActorTrait)
        members = span->members;
    else if (node && node->tag == StructTag)
        members = ((StructNode*)node)->spans;
    else if (node && node->tag == ModTraitTag)
        members = ((ModTraitNode*)node)->spans;
    int isenum = node && node->tag == StructTag && (node->flags & EnumType);
    int firstmember = 1;
    if (members) {
        for (uint32_t i = 0; i < members->count; ++i) {
            char mname[256];
            if (docWhat(members->items[i], isenum, mname, sizeof(mname)) == NULL)
                continue;
            printf("%s", firstmember ? "" : ", ");
            firstmember = 0;
            char mpath[1300];
            snprintf(mpath, sizeof(mpath), "%s.%s", path, mname);
            docJsonStr(mpath, strlen(mpath));
        }
    }
    printf("]}");
    if (members)
        docPrintItems(members, modpath, path, isenum, depth + 1);
}

static void docPrintItems(DclSpans *list, char *modpath, char *parentpath, int inEnum, int depth) {
    if (list == NULL)
        return;
    for (uint32_t i = 0; i < list->count; ++i) {
        DclSpan *span = list->items[i];
        if (span->kind == SpanExternBlock) {
            docPrintItems(span->members, modpath, parentpath, 0, depth);
            continue;
        }
        if ((span->node == NULL && !inEnum) || span->kind == SpanImport || span->kind == SpanUse
            || span->kind == SpanModLine || span->kind == SpanOther)
            continue;
        docPrintItem(span, modpath, parentpath, inEnum, depth);
    }
}

static void docModulePath(ModuleNode *mod, char *buf, size_t size) {
    INode *owner = mod->dclinfo.owner;
    if (owner && owner->tag == ModuleTag) {
        docModulePath((ModuleNode*)owner, buf, size);
        strncat(buf, ".", size - strlen(buf) - 1);
    }
    if (mod->namesym)
        strncat(buf, &mod->namesym->namestr, size - strlen(buf) - 1);
}

// The module's doc: its file's '//!' runs ahead of the file's first item
static void docPrintModDoc(ModuleNode *mod, Lexer *parentlex) {
    if (mod->spans == NULL || mod->spans->count == 0)
        return;
    Lexer *lexer = mod->spans->items[0]->lexer;
    if (lexer == parentlex)     // an inline 'mod x { }' has no file of its own
        return;
    char *first = NULL;
    for (uint32_t i = 0; i < mod->spans->count; ++i) {
        DclSpan *span = mod->spans->items[i];
        if (span->lexer == lexer && span->kind != SpanModLine && span->start
            && (first == NULL || span->start < first))
            first = span->start;
    }
    int none = 1;
    CmtRuns *runs = lexer->cmtruns;
    for (uint32_t i = 0; runs && i < runs->count; ++i) {
        CmtRun *run = &runs->items[i];
        if (run->kind != 'M' || (first && run->beg > first))
            continue;
        docJsonRun(run->beg, run->end, none);
        none = 0;
    }
}

// The modules already printed, so the sweep of the program's modules (a submodule
// is bound in its parent's namespace, not its nodes) never prints one twice
static ModuleNode *docDone[4096];
static uint32_t docDoneCount = 0;

static int docSeen(ModuleNode *mod) {
    for (uint32_t i = 0; i < docDoneCount; ++i)
        if (docDone[i] == mod)
            return 1;
    if (docDoneCount < 4096)
        docDone[docDoneCount++] = mod;
    return 0;
}

// Is mod the root, or owned by it through its chain of parent modules?
static int docUnder(ModuleNode *mod, ModuleNode *root) {
    for (INode *m = (INode*)mod; m && m->tag == ModuleTag; m = ((ModuleNode*)m)->dclinfo.owner)
        if (m == (INode*)root)
            return 1;
    return 0;
}

static int docModules(ModuleNode *mod, int first, Lexer *parentlex) {
    if (docSeen(mod))
        return first;
    if (mod->spans && mod->spans->count) {
        char path[512] = "";
        docModulePath(mod, path, sizeof(path));
        char *url = mod->spans->items[0]->lexer->url;
        printf("%s    {\"path\": ", first ? "\n" : ",\n");
        docJsonStr(path, strlen(path));
        printf(", \"file\": ");
        docJsonStr(url ? url : "", url ? strlen(url) : 0);
        printf(", \"doc\": \"");
        docPrintModDoc(mod, parentlex);
        printf("\"}");
        first = 0;
    }
    INode **nodep;
    uint32_t cnt;
    if (mod->nodes)
        for (nodesFor(mod->nodes, cnt, nodep))
            if ((*nodep)->tag == ModuleTag && *nodep != (INode*)mod)
                first = docModules((ModuleNode*)*nodep, first,
                    mod->spans && mod->spans->count ? mod->spans->items[0]->lexer : parentlex);
    return first;
}

static void docItems(ModuleNode *mod) {
    if (docSeen(mod))
        return;
    if (mod->spans && mod->spans->count) {
        char path[512] = "";
        docModulePath(mod, path, sizeof(path));
        docPrintItems(mod->spans, path, NULL, 0, 0);
    }
    INode **nodep;
    uint32_t cnt;
    if (mod->nodes)
        for (nodesFor(mod->nodes, cnt, nodep))
            if ((*nodep)->tag == ModuleTag && *nodep != (INode*)mod)
                docItems((ModuleNode*)*nodep);
}

// Print the documentation of the package just parsed, as one JSON document
void dclDocsPrint(Nodes *modules, int publicOnly) {
    ModuleNode *root = (ModuleNode*)nodesGet(modules, 0);
    docPublicOnly = publicOnly;
    printf("{\"schema\": 1, \"package\": ");
    char *name = root->namesym ? &root->namesym->namestr : "";
    docJsonStr(name, strlen(name));
    printf(", \"modules\": [");
    int first = docModules(root, 1, NULL);
    // The submodules, each in its parent's namespace: every module of the program the root owns
    for (uint32_t i = 1; i < modules->used; ++i) {
        ModuleNode *sub = (ModuleNode*)nodesGet(modules, i);
        if (docUnder(sub, root))
            first = docModules(sub, first, NULL);
    }
    printf("\n  ],\n  \"items\": [");
    docFirst = 1;
    docDoneCount = 0;
    docItems(root);
    for (uint32_t i = 1; i < modules->used; ++i) {
        ModuleNode *sub = (ModuleNode*)nodesGet(modules, i);
        if (docUnder(sub, root))
            docItems(sub);
    }
    printf("\n  ]\n}\n");
}
