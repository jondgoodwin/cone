/** Parse type signatures
 * @file
 *
 * The parser translates the lexer's tokens into IR nodes
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "parser.h"
#include "../ir/ir.h"
#include "../shared/memory.h"
#include "../shared/error.h"
#include "../ir/nametbl.h"
#include "../ir/shapeinfer.h"
#include "lexer.h"

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <inttypes.h>

// Parse a permission, return reference to defperm if not found
INode *parsePerm() {
    if (lexIsToken(PermToken)) {
        INode *perm = newPermUseNode((PermNode*)lex->val.ident->node);
        lexNextToken();
        return perm;
    }
    return unknownType;
}

// Parse the word a declaration begins with, 'let' or 'var', and return the
// permission it stands for: 'let' is 'imm' and 'var' is 'mut'. Unknown when the
// source writes none.
//
// A declaration names one storage location that only it owns, so the aliasing
// distinctions the reference permissions draw have nothing to say about it --
// MayAlias is read only off a reference type's permission, and MayAliasWrite is
// read nowhere. What is left to choose is whether the name may be given a new
// value, and 'let' and 'var' are the two that say it.
//
// 'imm' and 'mut' are the permissions of a reference, never the word of a
// declaration. One written here is reported with the word to write instead, and
// read as that word so that the rest of the declaration parses and checks as it
// was meant. Any other permission declares nothing and is reported as such.
INode *parseDclWord() {
    if (lexIsToken(LetToken) || lexIsToken(VarToken)) {
        INode *perm = newPermUseNode(lexIsToken(LetToken) ? immPerm : mutPerm);
        lexNextToken();
        return perm;
    }
    if (!lexIsToken(PermToken))
        return unknownType;
    INode *perm = parsePerm();
    INode *permdcl = itypeGetTypeDcl(perm);
    if (permdcl == (INode*)immPerm || permdcl == (INode*)mutPerm)
        errorMsgNode(perm, ErrorDclWord,
            "A declaration starts with 'let' (a name that never changes) or 'var' (a name that may be given a new value); 'imm' and 'mut' are permissions, written on references. Write '%s' here.",
            permdcl == (INode*)immPerm ? "let" : "var");
    else
        errorMsgNode(perm, ErrorInvType,
            "A declaration starts with 'let' or 'var'; '%s' is a permission, written on references",
            &inodeGetName(permdcl)->namestr);
    return perm;
}

// Parse the word a declaration carries, defaulting to 'defperm' when the source
// writes none.
//
// The defaults differ, and deliberately: a variable defaults to 'let', so
// mutation is opted into, while a field defaults to 'var', which per
// doc/manual/guide-structs.html means the container's permission governs.
//
// workitems/permissions.md records what is not settled here, including that a
// global needs a third answer this vocabulary cannot give.
INode *parseDclPerm(PermNode *defperm) {
    INode *perm = parseDclWord();
    if (perm->tag == UnknownTag)
        perm = (INode*)defperm;
    return perm;
}

// '@threadlocal' and '@workgroup' are written after a module global's
// let or var. With '@threadlocal' every thread has its own copy of the global,
// each starting from its initial value; with '@workgroup', on a GPU, every
// workgroup has its own, which its invocations share. Each is read wherever a
// declaration's let or var is, so that written on a local, a static, a
// parameter, a field or a module trait's global it is refused by its own
// diagnostic, and the declaration after it still parses. A global has one
// kind of storage, so the two together are refused.
uint16_t parseStorageAttr(int allowed) {
    uint16_t facts = 0;
    while (lexIsToken(ThreadLocalToken) || lexIsToken(WorkgroupToken)) {
        if (lexIsToken(ThreadLocalToken)) {
            if (!allowed)
                errorMsgLex(ErrorThreadLocalPlace,
                    "Only a global declared at module scope may be '@threadlocal', which gives it one copy per thread: 'var @threadlocal name'.");
            else if (facts & DclWorkgroup)
                errorMsgLex(ErrorWorkgroupPlace,
                    "A global is '@threadlocal' or '@workgroup', not both: one is a copy for each thread, the other a copy for each workgroup of a GPU's invocations.");
            facts |= DclThreadLocal;
        }
        else {
            if (!allowed)
                errorMsgLex(ErrorWorkgroupPlace,
                    "Only a global declared at module scope may be '@workgroup', which gives it one copy for each workgroup of a GPU's invocations: 'var @workgroup name'.");
            else if (facts & DclThreadLocal)
                errorMsgLex(ErrorWorkgroupPlace,
                    "A global is '@threadlocal' or '@workgroup', not both: one is a copy for each thread, the other a copy for each workgroup of a GPU's invocations.");
            facts |= DclWorkgroup;
        }
        lexNextToken();
    }
    if (!allowed || facts == (DclThreadLocal | DclWorkgroup))
        return 0;
    return facts;
}

// Parse a variable declaration
// A local the function being read declares: kept for an '&fn' literal read inside it
void parseNoteLocal(ParseState *parse, Name *name) {
    if (parse->loccnt == parse->loccap) {
        parse->loccap = parse->loccap ? parse->loccap * 2 : 32;
        parse->locnames = (Name**)realloc(parse->locnames, parse->loccap * sizeof(Name*));
    }
    parse->locnames[parse->loccnt++] = name;
}

VarDclNode *parseVarDcl(ParseState *parse, PermNode *defperm, uint16_t flags) {
    VarDclNode *varnode;
    INode *perm = parseDclPerm(defperm);
    uint16_t storage = parseStorageAttr(flags & ParseMayThreadLocal);

    // Obtain variable's name. 'let' and 'var' begin a declaration, so neither can
    // name one; the word is reported and read as the name, so that the rest of
    // the declaration parses as written instead of cascading.
    if (lexIsToken(LetToken) || lexIsToken(VarToken))
        errorMsgLex(ErrorNoIdent, "'%s' begins a declaration, so it cannot name a variable. Rename it.",
            &lex->val.ident->namestr);
    else if (!lexIsToken(IdentToken)) {
        errorMsgLex(ErrorNoIdent, "Expected variable name for declaration");
        parse->bodyp = parse->bodyendp = parse->nameendp = NULL;
        parse->typed = 0;
        parse->typep = parse->typeendp = NULL;
        return newVarDclFull(anonName, VarDclTag, unknownType, perm, NULL);
    }
    varnode = newVarDclNode(lex->val.ident, VarDclTag, perm);
    parseNoteLocal(parse, lex->val.ident);
    lexNextToken();
    if (storage & DclThreadLocal) {
        varnode->dclinfo.facts |= DclThreadLocal;
        // A copy per thread of a value no thread can change is one copy
        if (itypeGetTypeDcl(perm) == (INode*)immPerm)
            errorMsgNode((INode*)varnode, ErrorThreadLocalImm,
                "A thread-local global is a copy per thread so that each thread may change its own. A 'let' global never changes, so every copy would be the same: declare it 'var', or drop '@threadlocal'.");
    }
    if (storage & DclWorkgroup) {
        varnode->dclinfo.facts |= DclWorkgroup;
        // Nothing writes a value into a workgroup's copy but its invocations
        if (itypeGetTypeDcl(perm) == (INode*)immPerm)
            errorMsgNode((INode*)varnode, ErrorWorkgroupImm,
                "A '@workgroup' global is a copy for each workgroup, there for its invocations to write and read: declare it 'var'. A 'let' one would never hold a value.");
    }
    char *nameendp = lex->prevend;

    // Get value type, if provided: a ':' and the type
    char *typep = lex->tokp;
    // A local may be bound by a pattern a function runs, 'let rest using prefix("GET ") = line': the
    // call stands where the type does, and becomes the value once the matched value after '=' is known
    FnCallNode *usingcall = NULL;
    parse->usingdcl = 0;
    if ((flags & ParseMayUsing) && lexIsToken(UsingToken))
        usingcall = parseUsingCall(parse);
    else if (lexIsToken(ColonToken)) {
        lexNextToken();
        typep = lex->tokp;
        varnode->vtype = parseTypeReq(parse, "':'");
    }
    int typed = varnode->vtype != unknownType;
    char *typeendp = lex->prevend;

    // Get initialization value after '=', if provided
    char *bodyp = NULL, *bodyendp = NULL;
    if (lexIsToken(AssgnToken)) {
        if (!(flags&ParseMayImpl))
            errorMsgLex(ErrorBadImpl, "A default/initial value may not be specified here.");
        bodyp = lex->tokp;
        lexNextToken();
        if (lexIsToken(UndefToken)) {
            // 'undef' declares the variable with no value, exactly as leaving
            // the initializer off does: no value node, and no VarInitialized,
            // so flow tracks it as unvalued
            lexNextToken();
        }
        else
            // In a parameter list the comma begins the next parameter, so the
            // value must not be read as the head of a tuple
            varnode->value = (flags & ParseInList) ? parseSimpleExpr(parse) : parseAnyExpr(parse);
        bodyendp = lex->prevend;
    }
    else {
        if (!(flags&ParseMaySig))
            errorMsgLex(ErrorNoInit, "Must specify default/initial value.");
    }
    if (usingcall) {
        if (varnode->value == NULL)
            errorMsgNode((INode*)usingcall, ErrorUsingForm,
                "A binding by 'using' names the value to match after the call: 'let rest using prefix(\"GET \") = line else {...};'.");
        else {
            parseUsingMatchee(usingcall, varnode->value);
            varnode->value = (INode*)usingcall;
            varnode->vtype = parseUsingSome(usingcall);
            parse->usingdcl = 1;
        }
    }

    // A field folds, and so does a module's global: a global is the one-instance
    // analogue of a field, so its clause admits names of its type as names of the
    // module, reached through the global. Refused on a local, a parameter and a
    // type's static, so that the diagnostic is the fold's own rather than a
    // missing semicolon; the clause is read and dropped to recover.
    if (parseIsFoldClause()) {
        if (flags & ParseMayFold)
            varnode->fold = parseFoldClause(parse, FoldMayPub);
        else {
            errorMsgLex(ErrorBadFold, "Only a struct's field or a module's global may fold names in with 'use'.");
            parseFoldClause(parse, FoldRecover);
        }
    }

    // Where the name ends and the value is, for the span the caller records
    parse->bodyp = bodyp;
    parse->bodyendp = bodyendp;
    parse->nameendp = nameendp;
    parse->typed = typed;
    parse->typep = typed ? typep : NULL;
    parse->typeendp = typed ? typeendp : NULL;
    return varnode;
}

// Parse a named constant declaration
ConstDclNode *parseConstDcl(ParseState *parse, int member) {
    ConstDclNode *constnode;
    lexNextToken();

    // Obtain name
    if (!lexIsToken(IdentToken)) {
        errorMsgLex(ErrorNoIdent, "Expected name for const declaration");
        if (member)
            parseSkipToNextStmt();
        return newConstDclNode(anonName);
    }
    constnode = newConstDclNode(lex->val.ident);
    lexNextToken();

    // Get value type, if provided
    if (lexIsToken(ColonToken)) {
        lexNextToken();
        constnode->vtype = parseTypeReq(parse, "':'");
    }

    // Get initialization value after '=', if provided
    if (lexIsToken(AssgnToken)) {
        lexNextToken();
        constnode->value = parseAnyExpr(parse);
    }
    else {
        errorMsgLex(ErrorNoInit, "Must specify const value.");
    }
    if (member)
        parseEndOfMember();
    else
        parseEndOfStatement();

    return constnode;
}

// Is the lexer on an associated type's equality: a name followed by a lone '='?
int parseIsAssocEq() {
    if (!lexIsToken(IdentToken))
        return 0;
    char *p = lex->srcp;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        ++p;
    return *p == '=' && p[1] != '=';
}

// Parse 'Name = Type', with the lexer on the name
INode *parseAssocEq(ParseState *parse) {
    NamedValNode *node = newNamedValNode(NULL);
    node->flags |= FlagAssocEq;
    node->name = parseNameUse(parse);
    inodeLexCopy((INode*)node, node->name);
    lexNextToken();
    node->val = parseTypeReq(parse, "'='");
    return (INode*)node;
}

// Add an argument of a bracketed list. A positional argument after a named one
// is refused and left out; a lifetime is not positional.
void parseAddTypeArg(Nodes **args, INode *arg, int *named) {
    if (namedValIsAssocEq(arg))
        *named = 1;
    else if (*named && arg != NULL
        && !(arg->tag == NameUseTag && ((NameUseNode*)arg)->namesym->namestr == '\'')) {
        errorMsgNode(arg, ErrorAssocOrder,
            "A positional argument cannot follow 'Name = Type'. Write the positional arguments first.");
        return;
    }
    nodesAdd(args, arg);
}

// One bracketed argument of a type's name: a type, 'Name = Type', or the integer
// literal a number parameter takes ('is Lanes[3]')
static INode *parseTypeNameArg(ParseState *parse, char *after) {
    if (lexIsToken(IntLitToken))
        return parseAnyExpr(parse);
    return parseIsAssocEq() ? parseAssocEq(parse) : parseTypeReq(parse, after);
}

INode *parseTypeName(ParseState *parse) {
    INode *node = parseNameUse(parse);
    // A path through namespaces parses as a chain of member accesses, which
    // name resolution collapses once it knows what the base name is
    while (lexIsToken(DotToken))
        node = parseDotCall(parse, node, 0);
    if (lexIsToken(LBracketToken)) {
        FnCallNode *fncall = newFnCallNode(node, 8);
        fncall->flags |= FlagIndex;
        lexNextToken();
        int svinlist = parse->inlist;
        parse->inlist = 1;
        if (!lexIsToken(RBracketToken)) {
            int named = 0;
            parseAddTypeArg(&fncall->args, parseTypeNameArg(parse, "'['"), &named);
            while (lexIsToken(CommaToken)) {
                lexNextToken();
                parseAddTypeArg(&fncall->args, parseTypeNameArg(parse, "','"), &named);
            }
        }
        parse->inlist = svinlist;
        parseCloseTok(RBracketToken);
        node = (INode *)fncall;
    }
    return node;
}

// Is the lexer on 'tag', where a field's type is written?
//
// 'tag' is recognized here and nowhere else, so it is not a reserved word and
// 'pub tag: i32' still declares a field named 'tag'. What it names is the
// discriminant type an enum synthesizes for itself; an author writes it, as
// '_: tag', only to place that field somewhere other than position 0, which is
// done for alignment.
static int parseIsTagType() {
    return lexIsToken(IdentToken) && lex->val.ident == tagName;
}

// Parse the discriminant type, with the lexer on its 'tag'
static INode* parseTagType(ParseState *parse) {
    EnumNode *node = newEnumNode();
    lexNextToken();
    return (INode*)node;
}

// Parse what a fold clause admits, with the lexer past its 'use' and past the
// source type where one is written there: '*' with an optional 'but name, name',
// or 'name [as name], name [as name]'. Each listed name becomes an alias under
// its local spelling, positioned at the item, whose target spells the name in
// the source type; whether that is a field or a method is not known until the
// source type is, so the clause is expanded during name resolution, which is
// what binds each target.
//
// A star clause arrives with 'star' already set for the type-body form, whose
// default is the whole member set: naming a sibling is what asks for it, so the
// star has nothing left to say and may not be written.
//
// A long list may be written as a block instead, which is nothing but a way of
// spreading the same items over lines: the braces hold the list and nothing
// else, so a block is never a star clause and 'but' has no place in one.
static void parseFoldItems(ParseState *parse, FoldClause *fold, int maystar) {
    int block = 0;
    if (lexIsToken(LCurlyToken)) {
        block = 1;
        lexNextToken();
        fold->star = 0;
    }
    else if (maystar && lexIsToken(StarToken)) {
        fold->star = 1;
        lexNextToken();
    }
    if (fold->star) {
        if (lexIsToken(ButToken)) {
            lexNextToken();
            fold->excludes = newNodes(4);
            while (1) {
                if (!lexIsToken(IdentToken)) {
                    errorMsgLex(ErrorNoIdent, "Expected the name of a member to leave out of the fold");
                    break;
                }
                nodesAdd(&fold->excludes, (INode*)newMemberUseNode(lex->val.ident));
                lexNextToken();
                if (!lexIsToken(CommaToken))
                    break;
                lexNextToken();
            }
        }
        return;
    }
    while (1) {
        // A block may hold a trailing comma, and an empty one admits nothing
        if (block && lexIsToken(RCurlyToken))
            break;
        if (!lexIsToken(IdentToken)) {
            errorMsgLex(ErrorNoIdent, "Expected the name of a member to fold in");
            break;
        }
        NameUseNode *target = newMemberUseNode(lex->val.ident);
        AliasDclNode *alias = newAliasDclNode(lex->val.ident, (INode*)target);
        lexNextToken();
        if (lexIsToken(AsToken)) {
            lexNextToken();
            if (!lexIsToken(IdentToken)) {
                errorMsgLex(ErrorNoIdent, "Expected the name the folded member is known by here");
                break;
            }
            alias->namesym = lex->val.ident;
            lexNextToken();
        }
        nodesAdd(&fold->items, (INode*)alias);
        if (!lexIsToken(CommaToken))
            break;
        lexNextToken();
    }
    if (block)
        parseCloseTok(RCurlyToken);
    // 'but' leaves a name out of everything; a list admits only what it names
    if (lexIsToken(ButToken)) {
        errorMsgLex(ErrorBadFold, "'but' leaves a name out of a fold of every member. A listed fold admits only the names it lists.");
        lexNextToken();
        while (lexIsToken(IdentToken) || lexIsToken(CommaToken))
            lexNextToken();
    }
}

// Is the lexer on a fold clause: its 'use', or the 'pub' written before it? A
// 'pub' after a declaration is either that or the start of the next statement
// after a missing ';', and only the word after it can say which.
int parseIsFoldClause() {
    return lexIsToken(UseToken) || (lexIsToken(PubToken) && lexNextIsWord("use"));
}

// 'pub' comes first, before the keyword of whatever it makes public, as it does
// for every declaration. 'use pub' was the fold's own spelling, now retired, and
// it is refused at every site that admits a 'pub' fold, naming the one to write.
static char *usePubMsg = "'pub' comes first, before the keyword of what it makes public: write 'pub use', not 'use pub'.";

// A folded member of a field's type is as public as the field it is reached
// through, so a 'pub' on a field's fold would claim what the fold does not decide
static char *foldNoPubMsg = "A folded member is as visible as what it is reached through, so this fold has no visibility of its own to declare.";

// Parse a field's, a global's or an import's fold clause, with the lexer on its
// 'use' or on the 'pub' before it. The declaration's type is the source, so the
// clause is nothing but what it admits, and '*' is how it says every member.
//
// 'pub use' says the bindings it makes are visible outside the namespace folding
// them, which only a module has an answer for (FoldMayPub); a field's clause
// refuses it (FoldNoPub). 'fold->at' is the 'use', whichever was written.
FoldClause *parseFoldClause(ParseState *parse, int maypub) {
    int saidpub = 0;
    if (lexIsToken(PubToken)) {
        if (maypub == FoldNoPub)
            errorMsgLex(ErrorBadPub, "%s", foldNoPubMsg);
        saidpub = 1;
        lexNextToken();
    }
    FoldClause *fold = newFoldClause();
    lexNextToken();
    // The retired spelling. Taken as meant once refused, so that nothing after
    // it is reported for want of the 'pub' it asked for; at a field, the refusal
    // is the field's own, since no spelling of 'pub' is right there
    if (lexIsToken(PubToken)) {
        if (maypub == FoldMayPub)
            errorMsgLex(ErrorBadPub, "%s", usePubMsg);
        else if (maypub == FoldNoPub && !saidpub)
            errorMsgLex(ErrorBadPub, "%s", foldNoPubMsg);
        saidpub = 1;
        lexNextToken();
    }
    if (saidpub && maypub == FoldMayPub)
        fold->ispub = 1;
    parseFoldItems(parse, fold, 1);
    return fold;
}

// Parse what a 'use' statement admits of the source it has just named, and the
// end of the statement. Naming the source is what asks for its members, so every
// one of them is the default and there is no second spelling for it: '*' is
// refused with 'starmsg'. A name after the source starts a list.
static void parseUseAdmits(ParseState *parse, FoldClause *fold, char *starmsg, int member) {
    fold->star = 1;
    if (lexIsToken(StarToken)) {
        errorMsgLex(ErrorBadFold, "%s", starmsg);
        lexNextToken();
    }
    else if (lexIsToken(IdentToken))
        fold->star = 0;
    parseFoldItems(parse, fold, 0);
    if (member)
        parseEndOfMember();
    else
        parseEndOfStatement();
}

// Parse a type body's 'use' clause, with the lexer on the 'use': the sibling
// enrichment it folds in, then what it admits of it. Held in a field-like node,
// as a further name in an 'is' list is, because that is what carries a type
// expression and a fold clause through cloning; it is not a field and never
// joins the field list, since a sibling contributes no representation.
static FieldDclNode *parseUseSibling(ParseState *parse) {
    FieldDclNode *use = newFieldDclNode(anonName, (INode*)immPerm);
    FoldClause *fold = newFoldClause();
    use->fold = fold;
    lexNextToken();
    inodeLexCopy((INode*)use, fold->at);
    // A sibling fold declares no name of its own and every folded name carries
    // its target's visibility, so there is nothing here for 'pub' to say
    if (lexIsToken(PubToken)) {
        errorMsgLex(ErrorBadPub,
            "A sibling fold declares no name of its own, and each folded name carries its target's visibility.");
        lexNextToken();
    }
    use->vtype = parseTypeName(parse);
    // 'use str via view;' folds in the body this type lends: the type's own
    // 'view' method gives a borrow of a 'str', and the members of 'str' are
    // names of this type, each reached through that borrow. 'via' is read as
    // the connecting word only here, so it stays a name everywhere else.
    if (lexIsToken(IdentToken) && lex->val.ident == nametblFind("via", 3)) {
        lexNextToken();
        if (lexIsToken(IdentToken)) {
            use->via = lex->val.ident;
            lexNextToken();
            // Up to two more lenders, one for each permission a method's receiver
            // may ask: 'via view, viewMut, viewUni'
            while (lexIsToken(CommaToken)) {
                lexNextToken();
                if (!lexIsToken(IdentToken)) {
                    errorMsgLex(ErrorNoIdent, "Expected the name of another method this type lends the body through, as in 'use Array[T] via view, viewMut, viewUni;'");
                    break;
                }
                if (use->via2 == NULL)
                    use->via2 = lex->val.ident;
                else if (use->via3 == NULL)
                    use->via3 = lex->val.ident;
                else
                    errorMsgLex(ErrorBadFold, "A lend names at most three lenders: one for '&', one for '&mut' and one for '&uni'.");
                lexNextToken();
            }
        }
        else
            errorMsgLex(ErrorNoIdent, "Expected the name of the method this type lends the body through, as in 'use str via view;'");
    }
    parseUseAdmits(parse, fold,
        "A type body's 'use' brings in every member of what it names already; '*' says nothing more.", 1);
    return use;
}

// Parse a module's standalone 'use' statement, with the lexer on the 'use': the
// enum or submodule whose names it folds in as names of the module, then which
// of them. What follows the source is a type body's 'use' exactly -- every name
// by default, a list with 'as', a block, or every name 'but' some.
//
// 'pub use' makes the bindings public names of this module, so a module that
// imports this one with 'use *' receives them too. It is how core makes Some, None,
// Ok and Err bare in every program. The 'pub' is read with the statement's
// other leading words, before the 'use', and arrives as 'pubflag'.
//
// The source is a type expression, a path included, and nothing about what it
// names is known until name resolution; so the statement is held as written and
// expanded in the module's fold pass (foldModUseExpand), which is where an enum
// and a submodule part ways.
ModUseNode *parseModUse(ParseState *parse, uint16_t pubflag) {
    ModUseNode *use = newModUseNode();
    FoldClause *fold = use->fold;
    fold->ispub = pubflag ? 1 : 0;
    lexNextToken();
    // The retired spelling, refused and then taken as meant
    if (lexIsToken(PubToken)) {
        errorMsgLex(ErrorBadPub,
            "'pub' comes first, before the keyword of what it makes public: write 'pub use', as in 'pub use Colors;'.");
        fold->ispub = 1;
        lexNextToken();
    }
    use->source = parseTypeName(parse);
    parseUseAdmits(parse, fold,
        "A module's 'use' brings in every variant of the enum, or every public name of the submodule, it names already; '*' says nothing more.", 0);
    return use;
}

// Parse what follows a field's name: its type, an initial value and a fold
// clause. The node arrives already built, because an enum's body cannot tell a
// field from a bare-name variant until the name has been read and what follows it
// looked at -- and the node has to be built while the lexer is still on the name,
// so that a diagnostic about the member points there and not at its type.
//
// Its type may name the lifetimes of 'lifeowner', the struct it is a field of
// (an enum, for its variants' fields): lifeStructDeclare checks them.
static FieldDclNode *parseFieldDclBody(ParseState *parse, FieldDclNode *fldnode, StructNode *lifeowner) {
    INode *vtype;

    // Get value type, if provided
    StructNode *svlifestruct = parse->lifestruct;
    parse->lifestruct = lifeowner;
    char *typep = lex->tokp;
    if (lexIsToken(ColonToken)) {
        lexNextToken();
        typep = lex->tokp;
        if (parseIsTagType())
            fldnode->vtype = parseTagType(parse);
        else if ((vtype = parseTypeReq(parse, "':'")))
            fldnode->vtype = vtype;
    }
    parse->lifestruct = svlifestruct;
    char *typeendp = lex->prevend;

    // Get initialization value after '=', if provided
    char *valuep = NULL, *valueendp = NULL;
    if (lexIsToken(AssgnToken)) {
        lexNextToken();
        valuep = lex->tokp;
        fldnode->value = parseAnyExpr(parse);
        // A value that failed to parse has been reported and consumed nothing
        // when it is missing ('x: u64 = ;'): the token before it ends before
        // the text starts, so there is no text of it to keep
        if (fldnode->value == NULL || lex->prevend < valuep)
            valuep = NULL;
        else
            valueendp = lex->prevend;
    }
    if (parse->dcltexts)
        parseDclText(parse, (INode*)fldnode, fldnode->vtype != unknownType ? typep : NULL, typeendp, valuep, valueendp);

    // A fold clause takes its names from the field's type, so the type is written
    if (parseIsFoldClause()) {
        fldnode->fold = parseFoldClause(parse, FoldNoPub);
        if (fldnode->vtype == unknownType)
            errorMsgNode(fldnode->fold->at, ErrorBadFold, "A field that folds names in must write its type, which is where the names come from.");
    }

    return fldnode;
}


// Does a type name, as written, spell the declaration 'type' by its own name?
// A bare name, or that name instantiated with arguments. Asked before anything is
// resolved, so it sees only the spelling: a path or an alias reaching the same
// type is left for name resolution to find.
static int parseNamesType(INode *named, StructNode *type) {
    if (named->tag == FnCallTag)
        named = ((FnCallNode*)named)->objfn;
    return named->tag == NameUseTag && ((NameUseNode*)named)->namesym == type->namesym;
}

// Does this method's receiver, as written, name the enum: 'self: &Lamp', '&mut Lamp'
// or by value 'self Lamp'? Such a method is one function over the whole enum
// (structIsWholeEnumMethod), where 'self: &' and 'self: &Self' are the variant's.
static int parseNamesEnumReceiver(FnDclNode *fn, StructNode *enumnode) {
    if (fn->vtype == NULL || fn->vtype->tag != FnSigTag)
        return 0;
    Nodes *parms = ((FnSigNode*)fn->vtype)->parms;
    if (parms == NULL || parms->used == 0 || nodesGet(parms, 0)->tag != VarDclTag
        || ((VarDclNode*)nodesGet(parms, 0))->namesym != selfName)
        return 0;
    INode *type = ((VarDclNode*)nodesGet(parms, 0))->vtype;
    while (type && type->tag == RefTag)
        type = ((RefNode*)type)->vtexp;
    return type != NULL && parseNamesType(type, enumnode);
}

// Join a variant to the enum that declares it: the closed-type flags, the
// base link back to the enum, the tag number, and its name.
//
// The enum owns the layout, so the variant states none of it. Its tag number is
// assigned ascending from zero across the body unless the author pins one, after
// which numbering continues from there -- which is what lines an enum up with an
// external library's constants without renumbering the rest by hand.
static void parseAddVariant(ParseState *parse, StructNode *strnode, StructNode *substruct, StructNode **prior) {
    substruct->flags |= HasTagField | (strnode->flags & SameSize);

    // An extension's numbering cannot be settled here. Its base's variants come
    // first in its set and their values are not known until the base is resolved,
    // so an unpinned variant keeps 'TagUnassigned' and name resolution numbers it
    // after the base's last -- structEnumSeedVariants, in ir/types/struct.c.
    int deferred = strnode->extendsbase != NULL;
    if (substruct->tagstate == TagUnassigned && !deferred)
        structTagFollow(substruct, *prior);

    // The enum already says which enum a variant belongs to and what its type
    // parameters are, so a variant restating either is refused rather than ignored.
    // Reported on the variant, whose node carries the position of its name in
    // both of its spellings, rather than at whatever token the body ended on.
    // Its enum written in its own 'is' list was refused where the list was read,
    // and what else the list names is held as placeholders beside this base.
    if (substruct->genericinfo)
        errorMsgNode((INode*)substruct, ErrorVariantDcl,
            "%s takes its enum's type parameters; it may not declare its own.",
            &substruct->namesym->namestr);
    // A variant's fields are its enum's, spliced in, so it has no representation
    // of its own for an enrichment to stand on
    if (substruct->extendsbase) {
        errorMsgNode((INode*)substruct, ErrorVariantDcl,
            "%s takes its layout from the enum it is written inside; remove the 'extends'.",
            &substruct->namesym->namestr);
        substruct->extendsbase = NULL;
    }

    INode *traitref = (INode*)newNameUseNode(strnode->namesym);
    if (strnode->genericinfo) {
        substruct->genericinfo = newGenericInfo();
        substruct->genericinfo->parms = newNodes(strnode->genericinfo->parms->used);
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(strnode->genericinfo->parms, cnt, nodesp)) {
            GenVarDclNode *parm = newGVarDclNode(((GenVarDclNode*)*nodesp)->namesym);
            nodesAdd(&substruct->genericinfo->parms, (INode*)parm);
        }
        // traitref needs to be a generic-qualified base trait name
        FnCallNode *gentraitref = newFnCallNode(traitref, strnode->genericinfo->parms->used);
        gentraitref->flags |= FlagIndex;
        for (nodesFor(strnode->genericinfo->parms, cnt, nodesp)) {
            nodesAdd(&gentraitref->args, (INode*)newNameUseNode(((GenVarDclNode *)*nodesp)->namesym));
        }
        traitref = (INode *)gentraitref;
    }
    substruct->basetrait = traitref;

    // Two variants holding the same tag value are indistinguishable at a match,
    // so the second one is refused where it is written
    if (strnode->derived) {
        INode **nodesp;
        uint32_t cnt;
        for (nodesFor(strnode->derived, cnt, nodesp)) {
            char buf[24];
            if (structTagSame((StructNode*)*nodesp, substruct))
                errorMsgNode((INode*)substruct, ErrorDupTag,
                    "Tag value %s is already taken by variant %s.",
                    structTagText(substruct, buf), &((StructNode*)*nodesp)->namesym->namestr);
        }
    }
    else
        strnode->derived = newNodes(4);
    nodesAdd(&strnode->derived, (INode*)substruct);
    if (!deferred)
        *prior = substruct;

    // A MODULE NODE, BUT NOT A MODULE NAME. The variant stays on the module's
    // list, so the module's walks resolve, check and generate it as they always
    // have; what changes is where its name is bound, which is the enum's
    // namespace. So it is reached as 'Colors.Red', two enums may each have a
    // 'Quit', and a module that wants the name bare says so with 'use Colors;'.
    modAddNode(parse->mod, NULL, (INode*)substruct);
    // Declared inside the enum: the variant's symbols are spelled after the enum,
    // so the enum is its owner
    dclInfoJoin((INode*)substruct, (INode*)strnode);
    // One namespace for the enum's variants, fields and methods, so a variant may
    // not share a spelling with any of them. A member declared later in the body
    // reports the clash where it joins.
    Name *name = inodeGetName((INode*)substruct);
    if (name != anonName && namespaceAdd(&strnode->namespace, name, (INode*)substruct) != NULL)
        errorMsgNode((INode*)substruct, ErrorDupName,
            "%s is already a name of %s: a variant shares its enum's namespace with the enum's fields and methods.",
            &name->namestr, &strnode->namesym->namestr);
}

// Is this an enum that extends another? What such an enum declares beside its
// variants is what can be given to every variant of its set, the copies of its
// base's included: a method with a body, which is cloned into each of them, and a
// static function or a static, which stay the extension's own.
static int parseIsEnumExtension(int isenum, StructNode *strnode) {
    return isenum && strnode->extendsbase != NULL;
}

// Report a member an enum extension may not declare, at the token the member
// starts on, and then let the member be parsed as any other: one diagnostic is the
// whole of it. For a macro: it does not reach the copies of the base's variants,
// so it belongs on the base, whose members come along with the copies.
// A common field and a requirement each have a reason of their own, said where
// they are recognized.
static void parseEnumExtensionMember(int isenum, StructNode *strnode, char *what) {
    if (!parseIsEnumExtension(isenum, strnode))
        return;
    errorMsgLex(ErrorEnumExtends,
        "%s extends an enum, so beside its variants it declares methods with a body, static functions and statics: %s belongs on the enum it extends, and comes along with the variants it copies from there.",
        &strnode->namesym->namestr, what);
}

// An associated type in a trait's body, with the lexer on 'type' and a name
// after it: 'type Cursor: Iterator[T];', or unbounded, 'type Piece;'. It is a
// parameter of the trait that no use writes (FlagAssocType), appended after the
// written ones, its bound read as a generic parameter's is, '+'-joined, so name
// resolution folds it into the trait's constraints as it folds '[T: Ordered]'.
static void parseAssocType(ParseState *parse, StructNode *strnode) {
    lexNextToken();     // 'type'
    GenVarDclNode *parm = newGVarDclNode(lex->val.ident);
    parm->flags |= FlagAssocType;
    lexNextToken();
    if (lexIsToken(ColonToken)) {
        lexNextToken();
        if (!lexIsToken(IdentToken))
            errorMsgLexAfter(ErrorNoType, "Expected a trait after ':': an associated type is bounded as a type parameter is, 'type Cursor: Iterator[T];'");
        else {
            parm->annot = newNodes(2);
            nodesAdd(&parm->annot, parseType(parse));
            while (lexIsToken(PlusToken)) {
                lexNextToken();
                nodesAdd(&parm->annot, parseTypeReq(parse, "'+'"));
            }
        }
    }
    parseEndOfMember();
    if (strnode->genericinfo == NULL) {
        strnode->genericinfo = newGenericInfo();
        strnode->genericinfo->parms = newNodes(2);
    }
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(strnode->genericinfo->parms, cnt, nodesp)) {
        if (((GenVarDclNode*)*nodesp)->namesym == parm->namesym) {
            errorMsgNode((INode*)parm, ErrorDupName, "Duplicate name %s: a trait's associated type is named apart from its type parameters and its other associated types.",
                &parm->namesym->namestr);
            return;
        }
    }
    nodesAdd(&strnode->genericinfo->parms, (INode*)parm);
}

// Parse the '= value' pinning a variant's tag value, if one is written, leaving
// the tag unassigned when none is. Written where the variant's name is, both for
// a bare name and for a struct's.
//
// The value is kept whole, in 64 bits, with whether it is negative: whether it
// fits the enum's integer type is asked at type check (structSetTagWidth), once
// that type is known. Only a negative value past i64's smallest fits nothing.
static void parseVariantTagPin(StructNode *substruct) {
    substruct->tagstate = TagUnassigned;
    if (!lexIsToken(AssgnToken))
        return;
    lexNextToken();
    int negated = 0;
    if (lexIsToken(DashToken)) {
        negated = 1;
        lexNextToken();
    }
    if (!lexIsToken(IntLitToken)) {
        errorMsgLex(ErrorNotLit, "A variant's tag value is an integer literal, which may be negative.");
        return;
    }
    uint64_t magnitude = lex->val.uintlit;
    if (negated && magnitude > ((uint64_t)1 << 63)) {
        errorMsgLex(ErrorTagWidth,
            "Tag value -%" PRIu64 " is below -9223372036854775808, the smallest value an enum's integer type holds.",
            magnitude);
        magnitude = 0;
    }
    substruct->tagnbr = (int64_t)(negated ? 0 - magnitude : magnitude);
    substruct->tagstate = negated && magnitude != 0 ? TagNegative : TagNonNeg;
    lexNextToken();
}

// The source text of the type a type-variant holds ('T' of 'Some(T)'), kept beside the
// variant for parseEnumSupply, which writes the bodies of an enum that declares Serialize
// or Deserialize as text. A growing list, searched by variant: an enum has few.
typedef struct VariantText {
    StructNode *variant;
    char *start;
    size_t len;
} VariantText;
static VariantText *variantTexts = NULL;
static size_t variantTextCnt = 0, variantTextCap = 0;

static void parseVariantTextNote(StructNode *variant, char *start, char *end) {
    if (variantTextCnt == variantTextCap) {
        variantTextCap = variantTextCap ? variantTextCap * 2 : 64;
        variantTexts = (VariantText*)realloc(variantTexts, variantTextCap * sizeof(VariantText));
    }
    variantTexts[variantTextCnt].variant = variant;
    variantTexts[variantTextCnt].start = start;
    variantTexts[variantTextCnt].len = (size_t)(end - start);
    variantTextCnt++;
}

// Parse one variant of an enum's variant list, with the lexer just past its name
// and 'substruct' built for it. A bare name holds nothing; a name and a type in
// parentheses, 'Ok(i32)', is a variant that holds that type itself, with no name
// for it and no field to reach it by. Either may pin its tag value, '= 3', after
// whatever it holds. The same reading serves the first variant of a list and each
// one after a comma, so any of them may carry a payload.
//
// The type is read while the lexer is on it, so that a diagnostic about the
// variant's field points there, and may name the lifetimes of 'lifeowner', the
// enum.
static void parseVariantItem(ParseState *parse, StructNode *strnode, StructNode *lifeowner,
    StructNode *substruct, uint16_t variantflags, StructNode **prior) {
    strnode->flags |= HasTagField;
    substruct->tag = StructTag;
    substruct->flags |= variantflags;
    if (lexIsToken(LParenToken)) {
        lexNextToken();
        FieldDclNode *contents = newFieldDclNode(payloadName, (INode*)mutPerm);
        contents->index = 0;
        contents->flags |= FlagMethFld | FlagPub;
        StructNode *svlifestruct = parse->lifestruct;
        parse->lifestruct = lifeowner;
        char *payloadp = lex->tokp;
        contents->vtype = parseTypeReq(parse, "'(' of a variant");
        parseVariantTextNote(substruct, payloadp, lex->prevend);
        parse->lifestruct = svlifestruct;
        parseCloseTok(RParenToken);
        structAddField(substruct, contents);
    }
    parseVariantTagPin(substruct);
    parseAddVariant(parse, strnode, substruct, prior);
}

// An enum with fields in common has a name for everything it holds, so no
// variant of it is declared as a type, which has none ('Ok(i32);'). Reported at the
// first such variant, naming the first common field.
static void parseCheckTypeVariants(StructNode *strnode) {
    FieldDclNode *common = NULL;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&strnode->fields, cnt, nodesp)) {
        if ((*nodesp)->tag == FieldDclTag && !((*nodesp)->flags & (IsTagField | IsMixin))) {
            common = (FieldDclNode*)*nodesp;
            break;
        }
    }
    if (common == NULL || strnode->derived == NULL)
        return;
    for (nodesFor(strnode->derived, cnt, nodesp)) {
        StructNode *variant = (StructNode*)*nodesp;
        if (!structIsTypeVariant(variant))
            continue;
        errorMsgNode((INode*)variant, ErrorTypeVariant,
            "%s is declared as a type, and %s has fields every variant shares (%s), so every variant of it names what it holds. Declare %s as a struct: 'struct %s {value %s;}'.",
            &variant->namesym->namestr, &strnode->namesym->namestr, &common->namesym->namestr,
            &variant->namesym->namestr, &variant->namesym->namestr,
            structTypeVariantField(variant)->vtype->tag == NameUseTag
                ? &((NameUseNode*)structTypeVariantField(variant)->vtype)->namesym->namestr : "T");
        return;
    }
}

// What the items of a type's braces are read into: the type, and the state of the
// reading that more than one '#if' branch of the braces shares, since the braces
// of a branch open no scope of their own -- what it declares belongs to the type
typedef struct StructItems {
    StructNode *strnode;        // The type the items join
    int isenum;                 // It is an enum
    StructNode *lifeowner;      // The struct whose field names its lifetimes: an enum's, for its variants
    uint16_t methflags;         // What a method of it may be written as
    uint16_t fieldnbr;          // The index the next field takes
    StructNode *priortag;       // The variant the next unpinned one numbers on from
    int hasEnumFld;             // An enum has placed its discriminant
    int inloop;                 // The items are the body of a '#each #f in #fields(T)' (parsemeta.c)
} StructItems;

static void parseStructItems(ParseState *parse, StructItems *it);

// The members of a '#each #f in #fields(T)' in a generic type's braces, read through its '}'
static void parseStructLoopItems(ParseState *parse, void *ctx) {
    parseStructItems(parse, (StructItems*)ctx);
}

// A branch of a '#if' in a type's braces. A taken one joins the type; one the
// build does not take is read into a stand-in of the same kind, which is dropped
static INode *parseStructBranch(ParseState *parse, void *ctx, int mode) {
    StructItems *it = (StructItems*)ctx;
    if (mode == MetaTaken) {
        parseStructItems(parse, it);
        return NULL;
    }
    StructNode *real = it->strnode;
    // A branch that asks what a type parameter is: its fields and methods join the type,
    // each under the condition (a field's 'hashcond', a method's 'where', which an
    // instance reads as the member existing or not). Nothing else in a type's braces has a
    // condition to hold, so a static, a macro or an alias there is refused
    if (mode == MetaDeferred) {
        uint32_t f0 = real->fields.used, n0 = real->nodelist.used;
        parseStructItems(parse, it);
        for (uint32_t i = f0; i < real->fields.used; ++i) {
            FieldDclNode *fld = (FieldDclNode*)real->fields.nodes[i];
            if (fld->tag != FieldDclTag)
                continue;
            INode *cond = parseMetaMemberCond();
            if (fld->hashcond) {
                LogicNode *both = newLogicNode(AndLogicTag);
                inodeLexCopy((INode*)both, fld->hashcond);
                both->lexp = fld->hashcond;
                both->rexp = cond;
                cond = (INode*)both;
            }
            fld->hashcond = cond;
        }
        for (uint32_t i = n0; i < real->nodelist.used; ++i) {
            INode *member = real->nodelist.nodes[i];
            if (member->tag != FnDclTag) {
                errorMsgNode(member, ErrorMetaTypeFact,
                    "A '#if' that asks what a type parameter is holds fields and methods in a type's braces: a static, a macro or an alias has no condition to exist under.");
                continue;
            }
            FnDclNode *fn = (FnDclNode*)member;
            if (fn->where == NULL)
                fn->where = newNodes(2);
            nodesAdd(&fn->where, parseMetaMemberCond());
        }
        return NULL;
    }
    StructNode *stand = newStructNode(real->namesym);
    stand->tag = real->tag;
    stand->flags = real->flags;
    stand->genericinfo = real->genericinfo;
    stand->lifeparms = real->lifeparms;
    stand->basetrait = real->basetrait;
    stand->extendsbase = real->extendsbase;
    StructItems copy = *it;
    copy.strnode = stand;
    if (it->lifeowner == real)
        copy.lifeowner = stand;
    INsTypeNode *svtype = parse->typenode;
    parse->typenode = (INsTypeNode*)stand;
    parseStructItems(parse, &copy);
    parse->typenode = svtype;
    return NULL;
}

// Read a type's items -- fields, methods, variants, statics, macros -- from just
// after a '{' through the '}' that closes it. A '#if' inside reads the same
// items again, for the branch it takes
static void parseStructItems(ParseState *parse, StructItems *it) {
    StructNode *strnode = it->strnode;
    int isenum = it->isenum;
    StructNode *lifeowner = it->lifeowner;
    uint16_t methflags = it->methflags;
    while (!parseBlockEnd()) {
        // '#if' chooses which members exist, from the facts of the build
        if (lexIsToken(HashIfToken)) {
            // A question about a type parameter is held by a generic struct's fields and methods
            const char *nodefer = NULL;
            if (it->inloop)
                nodefer = "A '#if' that asks what a type parameter is is not built inside a '#each #f in #fields(T)' in a type's braces: a member made for each field would need a condition per field.";
            else if (strnode->genericinfo == NULL)
                nodefer = "A '#if' that asks what a type parameter is stands in the body of a generic type or function: this type has no type parameters.";
            else if (isenum || (strnode->flags & TraitType))
                nodefer = "A '#if' that asks what a type parameter is is not built in the body of an enum or a trait: a generic struct's fields and methods are conditioned by it.";
            parseHashIf(parse, parseStructBranch, it, nodefer, nodefer ? NULL :
                "A '#if' chain in a generic type's braces asks either about the build or about a type, not both: the include file keeps the chain whole and an importer reads the build's facts again for its own build, so a field or method could exist in the package's object and not in its importer, or the reverse. Put the build's fact in a '#if' of its own, around or inside the chain.");
            continue;
        }
        // '#each #f in #fields(T) { ... }' makes the members it holds once for each field of a type
        // parameter, in a generic struct's braces
        if (lexIsToken(HashEachToken) && !it->inloop && strnode->genericinfo && !isenum && !(strnode->flags & TraitType)) {
            StructItems loop = *it;
            loop.inloop = 1;
            parseHashEachMembers(parse, strnode, parseStructLoopItems, &loop);
            it->fieldnbr = loop.fieldnbr;
            continue;
        }
        if (lexIsToken(HashElifToken) || lexIsToken(HashElseToken) || lexIsToken(HashEachToken)) {
            parseMetaStray(parse);
            continue;
        }
        // A lone ';' is an empty declaration: ';' delimits the body's
        // declarations, so one after the last, one after a declaration that
        // ends in its own block and one before the first delimit nothing
        // between them, and are harmless
        if (lexIsToken(SemiToken)) {
            lexNextToken();
            continue;
        }
        // Where the member starts, at its 'pub', and its keyword after that:
        // each member's span is recorded once it is parsed (dclspan.h)
        char *mstart = lex->tokp;
        uint16_t pubflag = parsePub();
        char *mkw = lex->tokp;
        uint16_t staticflag = parseStatic();
        if (staticflag && (lexIsDclStart() || lexIsToken(IdentToken))) {
            // One copy shared by every value of the type: a variable in the
            // type's namespace, reached as Type.name from outside and by its
            // bare name from the type's own functions and methods. It is not
            // a field, so it has no slot in the value and no receiver.
            VarDclNode *var = parseVarDcl(parse, immPerm, ParseMayImpl | ParseMaySig | ParseMayThreadLocal);
            var->flags |= FlagStatic | pubflag;
            // A type's static may be '@threadlocal'; a workgroup's copy is a module global's kind of storage
            if (var->dclinfo.facts & DclWorkgroup) {
                errorMsgNode((INode*)var, ErrorWorkgroupPlace,
                    "Only a global declared at module scope may be '@workgroup', which gives it one copy for each workgroup of a GPU's invocations: 'var @workgroup name'.");
                var->dclinfo.facts &= ~DclWorkgroup;
            }
            iNsTypeAddStatic((INsTypeNode*)strnode, var);
            parseEndOfMember();
            parseSpan(parse, &strnode->spans, (INode*)var, mstart, mkw, SpanDcl);
            continue;
        }
        parseBadStatic(staticflag);
        // A fixed value of the type's own, folded where it is used and held in no
        // storage: reached as Type.name from outside and by its bare name from the
        // type's own functions, never through a value of the type
        if (lexIsToken(ConstToken)) {
            const char *refused = NULL;
            if ((strnode->flags & TraitType) && !isenum)
                refused = "a trait: a trait's requirement of a constant is not built";
            ConstDclNode *cdcl = parseConstDcl(parse, 1);
            cdcl->flags |= pubflag;
            if (refused)
                errorMsgNode((INode*)cdcl, ErrorConstPlace,
                    "A 'const' in the braces of a type is built for a struct or an enum; this is %s.", refused);
            else if (cdcl->namesym != anonName) {
                iNsTypeAddConst((INsTypeNode*)strnode, cdcl);
                parseSpan(parse, &strnode->spans, (INode*)cdcl, mstart, mkw, SpanDcl);
            }
            continue;
        }
        // 'extern' before a method or a type's function: defined elsewhere,
        // so written without a body, as an include file declares what a
        // package's object defines. Its symbol is the one the definition
        // has, spelled after the module and the type. A trait's methods and
        // a generic type's are copied into each implementer or instance,
        // which is where their bodies are needed, so they have no one
        // definition elsewhere to name
        uint16_t externflag = 0;
        // An enum's method whose receiver names the enum ('self: &Lamp') is one
        // function over the whole enum, defined in one place, so an include file
        // may declare it 'extern'. Which receiver is written is known only once
        // the signature is parsed, where it is checked
        int externenum = 0;
        if (lexIsToken(ExternToken)) {
            lexNextToken();
            if (!lexIsToken(FnToken)) {
                errorMsgLex(ErrorBadExtern,
                    "Inside a type, 'extern' declares a method or function defined elsewhere, written 'extern fn'. A field is part of the value, and is declared as it is.");
                parseSkipToNextStmt();
                continue;
            }
            if (isenum)
                externenum = 1;
            else if (strnode->flags & TraitType)
                errorMsgLex(ErrorBadExtern,
                    "A trait's method is a requirement each implementer meets, or a default copied into each, so it is defined in no one place for 'extern' to name.");
            else if (strnode->genericinfo)
                errorMsgLex(ErrorBadExtern,
                    "A generic type's methods are instantiated with it where it is used, so they are defined in no one place for 'extern' to name.");
            externflag = FlagExtern;
        }
        // 'async fn': an actor's behaviour, read as a method and noted as
        // one (parseactor.c). Anywhere else, and 'async' alone, it is
        // reported and the declaration passed over
        int behaviour = 0;
        // 'async fn name(..) yields T': an async generator, a method of a struct
        if (lexIsToken(AsyncToken) && parse->dcltexts == NULL && !isenum && !(strnode->flags & TraitType)
            && parseAsyncGenAhead()) {
            lexNextToken();
            parse->asyncgen = 1;
        }
        else if (lexIsToken(AsyncToken)) {
            char where[300];
            if (parse->dcltexts == NULL)
                snprintf(where, sizeof(where), "the body of %s %s",
                    isenum ? "enum" : (strnode->flags & TraitType) ? "trait" : "struct",
                    &strnode->namesym->namestr);
            behaviour = parseBehaviourWords(parse->dcltexts ? NULL : where);
            if (!behaviour)
                continue;
        }
        if (lexIsToken(FnToken) || behaviour) {
            FnDclNode *fn = (FnDclNode*)parseFn(parse, externflag ? ParseMayName | ParseMaySig | ParseMemberEnd : methflags);
            if (behaviour)
                nodesAdd(&parse->dcltexts->behaviours, (INode*)fn);
            fn->flags |= externflag;
            if (parse->vouching && externflag)
                fn->vouched = 1;
            parseExternFnCheck(fn);
            if (externenum && !parseNamesEnumReceiver(fn, strnode))
                errorMsgNode((INode*)fn, ErrorBadExtern,
                    "An enum's method is a requirement each variant meets, or a default copied into each, so it is defined in no one place for 'extern' to name, unless its receiver names the enum, as 'self: &%s'.",
                    &strnode->namesym->namestr);
            // A function whose name was missing is reported and not added:
            // the type's namespace binds names, and it has none
            if (fn->namesym) {
                Nodes *parms = ((FnSigNode *)fn->vtype)->parms;
                if (parms->used > 0 && ((VarDclNode*)nodesGet(parms, 0))->namesym == selfName)
                    fn->flags |= FlagMethFld;  // function is a method if first parm is 'self'
                // A method an extension declares is given to every variant of
                // its set, and most of those are copies of the base's, written
                // against the base with no body of their own to meet it in. So a
                // requirement declared here could never be met: it is declared on
                // the base, which is where the variants that implement it are.
                if (parseIsEnumExtension(isenum, strnode) && (fn->flags & FlagMethFld) && fn->value == NULL)
                    errorMsgNode((INode*)fn, ErrorEnumExtends,
                        "%s extends an enum, so the method %s needs a body: every variant of %s answers it, and the copies of its base's variants were written without it, with no body of their own to implement it in. Declare the requirement on the enum it extends.",
                        &strnode->namesym->namestr, &fn->namesym->namestr, &strnode->namesym->namestr);
                fn->flags |= pubflag;
                iNsTypeAddFn((INsTypeNode*)strnode, fn);
            }
            parseSpan(parse, &strnode->spans, (INode*)fn, mstart, mkw, SpanDcl);
        }
        else if (lexIsToken(MacroToken)) {
            // A macro is a member by the same rule as a function: it is a
            // method when its first parameter is 'self', and the receiver
            // stands in for that parameter when it is expanded
            parseEnumExtensionMember(isenum, strnode, "a macro");
            MacroDclNode *macro = parseMacro(parse, 1);
            if (macro->namesym != anonName) {
                Nodes *parms = macro->parms;
                if (parms->used > 0 && ((GenVarDclNode*)nodesGet(parms, 0))->namesym == selfName)
                    macro->flags |= FlagMethFld;
                macro->flags |= pubflag;
                iNsTypeAddMacro((INsTypeNode*)strnode, macro);
            }
            parseSpan(parse, &strnode->spans, (INode*)macro, mstart, mkw, SpanDcl);
        }
        else if (lexIsToken(UseToken)) {
            // A type body's 'use' folds in a SIBLING: another type that
            // declared this type's base, whose methods therefore already
            // take a receiver this type's values substitute for. Producer-side
            // composition, never a consumer-side import: ordinary lookup
            // inside a type comes from the enclosing module.
            //
            // It declares no name of its own, so there is nothing for 'pub'
            // to expose; each folded name carries its target's visibility.
            if (pubflag)
                errorMsgLex(ErrorBadPub, "'pub' may not precede a 'use', which declares no name of its own");
            // Only a struct enriches a concrete base, so only a struct has a
            // base to share with a sibling. An enum before a trait, because
            // an enum carries TraitType too: it is the closed abstraction
            // over its own variants.
            if (isenum)
                errorMsgLex(ErrorBadFold, "An enum's variant set is its identity: it has no concrete base to share with a sibling.");
            else if (strnode->flags & TraitType)
                errorMsgLex(ErrorBadFold, "A trait is an abstraction: it has no concrete base to share with a sibling, and nothing of its own to fold through.");
            FieldDclNode *use = parseUseSibling(parse);
            if (strnode->siblings == NULL)
                strnode->siblings = newNodes(4);
            nodesAdd(&strnode->siblings, (INode*)use);
            parseSpan(parse, &strnode->spans, (INode*)use, mstart, mkw, SpanMember);
        }
        else if (lexIsToken(MixinToken)) {
            // 'mixin' is retired: what it took in is declared with 'is' on the
            // declaration line, the type's, the enum's or the variant's, where
            // every abstraction a type complies with is named in one list.
            // Reported once, at the keyword, and the statement read through so
            // that the body recovers. A parse diagnostic ends the compile before
            // name resolution, so nothing is built for it.
            errorMsgLex(ErrorMixin,
                "'mixin' is retired: declare conformance with 'is' on the declaration line -- the type's, the enum's or the variant's -- as in 'struct Gauge is Meter'.");
            lexNextToken();
            parseType(parse);
            if (parseIsFoldClause())
                parseFoldClause(parse, FoldRecover);
            parseEndOfStatement();
        }
        // 'type Cursor: Iterator[T];' in a trait: an associated type, a type
        // its implementer chooses and says by the shape of its methods
        // (generic.c, "Associated types"). 'type' is a contextual word, read
        // only here and only before a name, so a field named 'type' stays legal
        else if ((strnode->flags & TraitType) && !isenum && lexIsToken(IdentToken)
            && lex->val.ident == typeWordName && lexPeekIsIdent()) {
            parseAssocType(parse, strnode);
            parseSpan(parse, &strnode->spans, NULL, mstart, mkw, SpanMember);
        }
        // 'alias Cursor = ListIter[T];' in a type: a name for a type, in the
        // type's namespace, which is how a type says an associated type of a
        // trait it meets outright rather than by the shape of its methods
        else if (lexIsToken(AliasToken) && !(strnode->flags & TraitType)) {
            AliasDclNode *alias = parseAlias(parse);
            if (alias) {
                alias->flags |= pubflag;
                nodelistAdd(&strnode->nodelist, (INode*)alias);
                if (namespaceAdd(&strnode->namespace, alias->namesym, (INode*)alias) != NULL)
                    errorMsgNode((INode*)alias, ErrorDupName,
                        "Duplicate name %s: an alias shares its type's namespace with fields and methods.", &alias->namesym->namestr);
            }
            parseSpan(parse, &strnode->spans, (INode*)alias, mstart, mkw, SpanMember);
        }
        else if (lexIsDclStart() || lexIsToken(IdentToken) || parseMetaIsGenName()) {
            int hadperm = lexIsDclStart();
            INode *perm = parseDclPerm(mutPerm);
            parseStorageAttr(0);
            // A field of a '#each #f in #fields(T)' is named '#f' or '#name("get", #f)' (parsemeta.c)
            int isgen = parseMetaIsGenName();
            if (!isgen && !lexIsToken(IdentToken)) {
                errorMsgLex(ErrorNoIdent, "Expected field name for declaration");
                parseSkipToNextStmt();
                continue;
            }
            // Built while the lexer is still on the name, so that a
            // diagnostic about this member points at the name rather than at
            // whatever follows it
            FieldDclNode *field = newFieldDclNode(isgen ? anonName : lex->val.ident, perm);
            if (isgen) {
                Name *genname = it->inloop ? parseMetaGenName(parse, &field->gen) : NULL;
                if (!it->inloop)
                    errorMsgLex(ErrorMetaGenName, "A generated name, '#f' or '#name(...)', names a member inside a '#each #f in #fields(T)' in a generic type's braces.");
                if (genname == NULL) {
                    parseSkipToNextStmt();
                    continue;
                }
                field->namesym = genname;
            }
            else
                lexNextToken();

            // In an enum, a bare name is an empty struct variant -- which is
            // what makes one construct serve both the payload-carrying form
            // and the plain set of named symbols. What follows the name says
            // which was written: a separator, a pinned tag value or the end of
            // the body makes it a variant, so does a type in parentheses, 'Ok(i32)', which is a
            // variant that holds that type itself, with no name for it and no
            // field to reach it by, and anything else is a common field's
            // type. A name and a type after a ':' is always a common field
            // ('time: datetime;'), and so is one whose type is a tuple
            // ('t: (A, B);').
            //
            // The variants are a comma-separated list, and any of them may
            // carry a payload. The list is one declaration, so it ends as
            // any does: with the ';', which the '}' closing the body stands
            // in for on the last.
            if (isenum && (lexIsToken(CommaToken) || lexIsToken(SemiToken) || lexIsToken(AssgnToken)
                || lexIsToken(RCurlyToken) || (!hadperm && lexIsToken(LParenToken)))) {
                uint16_t variantflags = pubflag | (strnode->flags & FlagPub);
                StructNode *substruct = newStructNode(field->namesym);
                inodeLexCopy((INode*)substruct, (INode*)field);  // the name's position
                parseVariantItem(parse, strnode, lifeowner, substruct, variantflags, &it->priortag);
                int listbroke = 0;
                // Each variant has a span of its own, so that each can carry its '///' doc: the
                // one before a ',' ends where its variant does, and the last ends with the list
                char *vstart = mstart;
                while (lexIsToken(CommaToken)) {
                    parseSpan(parse, &strnode->spans, NULL, vstart, vstart == mstart ? mkw : vstart, SpanMember);
                    lexNextToken();
                    if (!lexIsToken(IdentToken)) {
                        errorMsgLex(ErrorNoIdent, "Expected the name of the next variant");
                        listbroke = 1;
                        vstart = NULL;
                        break;
                    }
                    // On the name, so this one needs no position copied
                    vstart = lex->tokp;
                    StructNode *next = newStructNode(lex->val.ident);
                    lexNextToken();
                    parseVariantItem(parse, strnode, lifeowner, next, variantflags, &it->priortag);
                }
                // A list cut short by a comma with no name after it has been
                // reported; what ends it is not reported a second time
                if (listbroke) {
                    if (lexIsToken(SemiToken))
                        lexNextToken();
                }
                else
                    parseEndOfMember();
                if (vstart)
                    parseSpan(parse, &strnode->spans, NULL, vstart, vstart == mstart ? mkw : vstart, SpanMember);
                continue;
            }

            parseFieldDclBody(parse, field, lifeowner);
            // A common field is part of every variant's layout, the copies of the
            // base's included, and their methods were written against the
            // base's: the fields they read sit where the base put them. The
            // discriminant is one of those fields, and the base's.
            if (parseIsEnumExtension(isenum, strnode)) {
                if (field->vtype->tag == EnumTag)
                    errorMsgNode((INode*)field, ErrorEnumExtends,
                        "%s takes its base's discriminant, so where its tag is laid out was settled on the enum it extends.",
                        &strnode->namesym->namestr);
                else
                    errorMsgNode((INode*)field, ErrorEnumExtends,
                        "%s extends an enum, so it declares no common field: %s would change the layout of the copies of its base's variants, whose methods were written against the base's. Declare it on the enum it extends.",
                        &strnode->namesym->namestr, &field->namesym->namestr);
            }
            field->index = it->fieldnbr++;
            field->flags |= FlagMethFld | pubflag;
            // Only a struct folds: a trait and an enum are abstractions over
            // their implementers, with no organizing details of their own to
            // fold through
            if (field->fold && (strnode->flags & TraitType))
                errorMsgNode(field->fold->at, ErrorBadFold, "Only a struct folds a field's members in. A trait and an enum have no organizing details of their own to fold through.");
            // An enum's first 'tag'-typed field is its discriminant, written
            // only to place it somewhere other than position 0, which is done
            // for alignment. Marked here because a variant copies the enum's
            // fields as soon as it is name resolved, ahead of the enum's type
            // check; type check validates the mark and refuses a second one.
            //
            // Only an enum carries a discriminant at all: it is the tag that
            // says which variant a value holds, and a struct, a trait and a
            // variant each have nothing for one to distinguish.
            if (field->vtype->tag == EnumTag) {
                if (!isenum)
                    errorMsgNode((INode*)field, ErrorInvType,
                        "Only an enum carries a discriminant: there is nothing here for a tag to tell apart.");
                else if (!it->hasEnumFld && strnode->basetrait == NULL)
                    field->flags |= IsTagField;
                it->hasEnumFld = 1;
            }
            structAddField(strnode, field);
            parseEndOfMember();
            parseSpan(parse, &strnode->spans, (INode*)field, mstart, mkw, SpanMember);
        }
        else if (lexIsToken(StructToken)) {
            // A struct written inside an enum is one of its variants.
            //
            // Only an enum: a trait is the open abstraction, and its
            // implementers are ordinary structs declared beside it that name
            // it with 'is'. A closed set of variants is an enum, which
            // is where the tag and the exhaustive match live.
            if (isenum) {
                strnode->flags |= HasTagField;

                // A variant is as visible as its enum: a use that can name
                // the enum can match on it. It may also be declared 'pub' itself.
                StructNode *substruct = (StructNode *)parseStruct(parse, pubflag | (strnode->flags & FlagPub));
                parseAddVariant(parse, strnode, substruct, &it->priortag);
                parseSpan(parse, &strnode->spans, (INode*)substruct, mstart, mkw, SpanDcl);
            }
            else if (strnode->flags & TraitType) {
                errorMsgLex(ErrorOpenTrait, "A trait is open: its implementers are declared beside it and name it with 'is'. A closed set of variants is an 'enum'.");
                parseStruct(parse, 0);
            }
            else {
                errorMsgLex(ErrorNoIdent, "A type may not be declared inside a struct: declare it beside the struct, and alias it inside the struct if you want the path.");
                parseStruct(parse, 0);
            }
        }
        else {
            errorMsgLex(ErrorNoSemi, "Unknown struct statement.");
            parseSkipToNextStmt();
        }
    }
}

// ---- The Serialize and Deserialize an enum is given, written as text ----
//
// An enum that declares core's Serialize or Deserialize[Self] and writes no 'serialize'
// or 'deserialize' is given one, as a struct is (structSerializeCheck). A struct's body
// is a call of a generic walk over '#fields'; an enum's is a match over its variants,
// which no generic can write without a way to list them (design chat, 17 Nov 2026: the
// compiler writes the body, and no '#variants' fact is added). So the method is written
// here, where the variants are known, as the Cone an author would write, and read by the
// parser as if it stood in the enum's braces. Everything after is the path of a method
// written by hand.

typedef struct SupplyBuf {
    char *text;
    size_t len;
    size_t cap;
} SupplyBuf;

static void supplyAdd(SupplyBuf *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char piece[1024];
    int n = vsnprintf(piece, sizeof(piece), fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if (n >= (int)sizeof(piece))
        n = (int)sizeof(piece) - 1;
    if (b->len + (size_t)n + 1 > b->cap) {
        b->cap = (b->len + (size_t)n + 1) * 2;
        b->text = (char*)realloc(b->text, b->cap);
    }
    memcpy(b->text + b->len, piece, (size_t)n);
    b->len += (size_t)n;
    b->text[b->len] = '\0';
}

static void supplyAddText(SupplyBuf *b, const char *src, size_t len) {
    if (b->len + len + 1 > b->cap) {
        b->cap = (b->len + len + 1) * 2;
        b->text = (char*)realloc(b->text, b->cap);
    }
    memcpy(b->text + b->len, src, len);
    b->len += len;
    b->text[b->len] = '\0';
}

// Is this 'is' entry the trait of this name: 'Serialize', or 'Deserialize[...]'?
static int supplyIsTrait(INode *entry, const char *name) {
    if (entry != NULL && entry->tag == FnCallTag)
        entry = ((FnCallNode*)entry)->objfn;
    // An entry the parser could not read as a name ('is [X]') is a name use with no name, which
    // the parser has already reported
    if (entry == NULL || entry->tag != NameUseTag || ((NameUseNode*)entry)->namesym == NULL)
        return 0;
    return strcmp(&((NameUseNode*)entry)->namesym->namestr, name) == 0;
}

// Does the enum's 'is' list, unconditional or conditional, name the trait?
static int supplyDeclares(StructNode *en, const char *name) {
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&en->fields, cnt, nodesp))
        if (((*nodesp)->flags & IsMixin) && (*nodesp)->tag == FieldDclTag
            && supplyIsTrait(((FieldDclNode*)*nodesp)->vtype, name))
            return 1;
    if (en->condis)
        for (nodesFor(en->condis, cnt, nodesp))
            if (supplyIsTrait(((FieldDclNode*)*nodesp)->vtype, name))
                return 1;
    return 0;
}

// Has the enum's body a method of this name (written by the author)?
static int supplyHasMethod(StructNode *en, const char *name) {
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&en->nodelist, cnt, nodesp))
        if ((*nodesp)->tag == FnDclTag && strcmp(&((FnDclNode*)*nodesp)->namesym->namestr, name) == 0)
            return 1;
    return 0;
}

// How a variant holds its data: nothing, one type (declared 'V(T)'), or named fields
typedef enum { SupplyUnit, SupplyType, SupplyRecord } SupplyKind;

static SupplyKind supplyKind(StructNode *variant) {
    if (structIsTypeVariant(variant))
        return SupplyType;
    INode **nodesp;
    uint32_t cnt;
    for (nodelistFor(&variant->fields, cnt, nodesp))
        if (!((*nodesp)->flags & (IsTagField | IsMixin)))
            return SupplyRecord;
    return SupplyUnit;
}

static VariantText *supplyPayloadText(StructNode *variant) {
    for (size_t i = 0; i < variantTextCnt; ++i)
        if (variantTexts[i].variant == variant)
            return &variantTexts[i];
    return NULL;
}

static void supplyWhere(SupplyBuf *b, StructNode *en, const char *trait, int ofself) {
    if (en->genericinfo == NULL || en->genericinfo->parms == NULL || en->genericinfo->parms->used == 0)
        return;
    INode **nodesp;
    uint32_t cnt;
    supplyAdd(b, " where ");
    int first = 1;
    for (nodesFor(en->genericinfo->parms, cnt, nodesp)) {
        char *pname = &inodeGetName(*nodesp)->namestr;
        if (!first)
            supplyAdd(b, ", ");
        first = 0;
        if (ofself)
            supplyAdd(b, "%s is %s[%s]", pname, trait, pname);
        else
            supplyAdd(b, "%s is %s", pname, trait);
    }
}

// The enum's own type as written inside it, 'E' or 'E[T, U]', and the same for naming
// a variant of it as a value ('None[T]')
static void supplyTypeArgs(SupplyBuf *b, StructNode *en) {
    if (en->genericinfo == NULL || en->genericinfo->parms == NULL || en->genericinfo->parms->used == 0)
        return;
    INode **nodesp;
    uint32_t cnt;
    int first = 1;
    supplyAdd(b, "[");
    for (nodesFor(en->genericinfo->parms, cnt, nodesp)) {
        supplyAdd(b, first ? "%s" : ", %s", &inodeGetName(*nodesp)->namestr);
        first = 0;
    }
    supplyAdd(b, "]");
}

// Write the text of the methods an enum is owed, and read it as the enum's items.
// Not for an enum with fields in common, one that extends another, or one with
// lifetimes: those keep to a body of the author's own.
static void parseEnumSupply(ParseState *parse, StructItems *items) {
    StructNode *en = items->strnode;
    if (en->derived == NULL || en->extendsbase || en->lifeparms)
        return;
    int wantser = supplyDeclares(en, "Serialize") && !supplyHasMethod(en, "serialize");
    int wantdes = supplyDeclares(en, "Deserialize") && !supplyHasMethod(en, "deserialize");
    int wanteq = supplyDeclares(en, "Eq") && !supplyHasMethod(en, "==");
    int wanthash = supplyDeclares(en, "Hash") && !supplyHasMethod(en, "hash");
    INode **nodesp;
    uint32_t cnt;
    if (!wantser && !wantdes && !wanteq && !wanthash)
        return;
    for (nodelistFor(&en->fields, cnt, nodesp))
        if (!((*nodesp)->flags & (IsTagField | IsMixin)))
            return;
    char *ename = &en->namesym->namestr;
    SupplyBuf b = {NULL, 0, 0};
    SupplyBuf tn = {NULL, 0, 0};       // 'E' or 'E[T]'
    supplyAdd(&tn, "%s", ename);
    supplyTypeArgs(&tn, en);

    if (wantser) {
        supplyAdd(&b, "pub fn serialize(self: &%s, s: &<uni Serializer + ShapeKeeping) inline", tn.text);
        supplyWhere(&b, en, "Serialize", 0);
        supplyAdd(&b, " {\n  match self {\n");
        uint32_t index = 0;
        for (nodesFor(en->derived, cnt, nodesp)) {
            StructNode *v = (StructNode*)*nodesp;
            char *vname = &v->namesym->namestr;
            switch (supplyKind(v)) {
            case SupplyUnit:
                supplyAdd(&b, "    case is %s { s.unitVariant(\"%s\", %uu32, \"%s\"); }\n", vname, ename, index, vname);
                break;
            case SupplyType:
                supplyAdd(&b, "    case let %s(v) { s.beginVariant(\"%s\", %uu32, \"%s\", 1usize); serializeValue(v, s); s.endVariant(); }\n",
                    vname, ename, index, vname);
                break;
            case SupplyRecord:
                supplyAdd(&b, "    case let %s(v) { s.beginVariant(\"%s\", %uu32, \"%s\", 1usize); serializeRecord(v, s); s.endVariant(); }\n",
                    vname, ename, index, vname);
                break;
            }
            index++;
        }
        supplyAdd(&b, "  }\n}\n");
    }

    // '==' takes '&', as Eq requires; 'hash' feeds the variant's position as one u32. For an
    // enum whose variants carry nothing the two read the position with a match; one with a
    // payload compares, or feeds, the payload after the position (type check refuses a payload
    // field with no '==' or no hash, at the field: structEnumDeriveCheck)
    int haspayload = 0;
    for (nodesFor(en->derived, cnt, nodesp))
        if (supplyKind((StructNode*)*nodesp) != SupplyUnit)
            haspayload = 1;
    if (haspayload && wanteq) {
        supplyAdd(&b, "pub fn `==`(self: &%s, o: &%s) bool", tn.text, tn.text);
        supplyWhere(&b, en, "Eq", 0);
        supplyAdd(&b, " {\n  match self {\n");
        for (nodesFor(en->derived, cnt, nodesp)) {
            StructNode *v = (StructNode*)*nodesp;
            char *vname = &v->namesym->namestr;
            switch (supplyKind(v)) {
            case SupplyUnit:
                supplyAdd(&b, "    case is %s { match o { case is %s { true } else { false } } }\n", vname, vname);
                break;
            case SupplyType:
                supplyAdd(&b, "    case let %s(x) { match o { case let %s(y) { x == y } else { false } } }\n", vname, vname);
                break;
            case SupplyRecord: {
                supplyAdd(&b, "    case let %s(x) { match o { case let %s(y) { ", vname, vname);
                int first = 1;
                INode **fp;
                uint32_t fcnt;
                for (nodelistFor(&v->fields, fcnt, fp)) {
                    if ((*fp)->flags & (IsTagField | IsMixin))
                        continue;
                    char *fname = &((FieldDclNode*)*fp)->namesym->namestr;
                    supplyAdd(&b, "%sx.%s == y.%s", first ? "" : " && ", fname, fname);
                    first = 0;
                }
                supplyAdd(&b, " } else { false } } }\n");
                break;
            }
            }
        }
        supplyAdd(&b, "  }\n}\n");
    }
    if (haspayload && wanthash) {
        supplyAdd(&b, "pub fn hash(self: &%s, h: &uni Hasher)", tn.text);
        supplyWhere(&b, en, "Hash", 0);
        supplyAdd(&b, " {\n  match self {\n");
        uint32_t index = 0;
        for (nodesFor(en->derived, cnt, nodesp)) {
            StructNode *v = (StructNode*)*nodesp;
            char *vname = &v->namesym->namestr;
            switch (supplyKind(v)) {
            case SupplyUnit:
                supplyAdd(&b, "    case is %s { h.writeU32(%uu32); }\n", vname, index);
                break;
            case SupplyType:
                supplyAdd(&b, "    case let %s(x) { h.writeU32(%uu32); x.hash(h); }\n", vname, index);
                break;
            case SupplyRecord: {
                supplyAdd(&b, "    case let %s(x) { h.writeU32(%uu32);", vname, index);
                INode **fp;
                uint32_t fcnt;
                for (nodelistFor(&v->fields, fcnt, fp)) {
                    if ((*fp)->flags & (IsTagField | IsMixin))
                        continue;
                    supplyAdd(&b, " x.%s.hash(h);", &((FieldDclNode*)*fp)->namesym->namestr);
                }
                supplyAdd(&b, " }\n");
                break;
            }
            }
            index++;
        }
        supplyAdd(&b, "  }\n}\n");
    }
    for (int which = 0; which < 2 && !haspayload; ++which) {
        if (which == 0 ? !wanteq : !wanthash)
            continue;
        if (which == 0)
            supplyAdd(&b, "pub fn `==`(self: &%s, o: &%s) bool {\n", tn.text, tn.text);
        else
            supplyAdd(&b, "pub fn hash(self: &%s, h: &uni Hasher) {\n", tn.text);
        for (int side = 0; side < (which == 0 ? 2 : 1); ++side) {
            supplyAdd(&b, "  var %s = 0u32;\n  match %s {\n", side ? "b" : "a", side ? "o" : "self");
            uint32_t index = 0;
            for (nodesFor(en->derived, cnt, nodesp))
                supplyAdd(&b, "    case is %s { %s = %uu32; }\n", &((StructNode*)*nodesp)->namesym->namestr,
                    side ? "b" : "a", index++);
            supplyAdd(&b, "  }\n");
        }
        supplyAdd(&b, which == 0 ? "  a == b\n}\n" : "  h.writeU32(a);\n}\n");
    }

    if (wantdes) {
        supplyAdd(&b, "pub fn deserialize(d: &<uni Deserializer + ShapeKeeping, r: *MemRegion) Result[%s, DataError] inline", tn.text);
        supplyWhere(&b, en, "Deserialize", 1);
        supplyAdd(&b, " {\n  d.beginVariant()?;\n  let table = VariantTable(\"%s\", \"", ename);
        int first = 1;
        for (nodesFor(en->derived, cnt, nodesp)) {
            StructNode *v = (StructNode*)*nodesp;
            supplyAdd(&b, "%s%s%s", first ? "" : "|", supplyKind(v) == SupplyUnit ? "" : "+", &v->namesym->namestr);
            first = 0;
        }
        supplyAdd(&b, "\");\n  let which = d.matchVariant(&table)?;\n");
        uint32_t index = 0;
        for (nodesFor(en->derived, cnt, nodesp)) {
            StructNode *v = (StructNode*)*nodesp;
            char *vname = &v->namesym->namestr;
            supplyAdd(&b, "  if which == %uusize {\n", index);
            switch (supplyKind(v)) {
            case SupplyUnit:
                supplyAdd(&b, "    d.endVariant()?;\n    return Ok[%s, DataError](%s", tn.text, vname);
                supplyTypeArgs(&b, en);
                supplyAdd(&b, ");\n");
                break;
            case SupplyType: {
                VariantText *pt = supplyPayloadText(v);
                supplyAdd(&b, "    let v = deserializeValue[");
                if (pt)
                    supplyAddText(&b, pt->start, pt->len);
                supplyAdd(&b, "](d, r)?;\n    d.endVariant()?;\n    return Ok[%s, DataError](%s", tn.text, vname);
                supplyTypeArgs(&b, en);
                supplyAdd(&b, "(v));\n");
                break;
            }
            case SupplyRecord:
                supplyAdd(&b, "    let v = deserializeRecord[%s](d, r)?;\n    d.endVariant()?;\n    let e: %s = v;\n    return Ok[%s, DataError](e);\n",
                    vname, tn.text, tn.text);
                break;
            }
            supplyAdd(&b, "  }\n");
            index++;
        }
        supplyAdd(&b, "  Err[%s, DataError](DataError.custom(\"the variant read is not one the enum has\"))\n}\n", tn.text);
    }
    supplyAdd(&b, "}\n");

    // Read it as items of the enum's braces, then return to the lexer in use
    trustAddRange(b.text, b.text + strlen(b.text));
    lexPush(lexNew(b.text, "<supplied by the compiler>"));
    parseStructItems(parse, items);
    lexPop();
    // A '==' or 'hash' written over a payload is marked, for the field checks of type check
    // (structEnumDeriveCheck); the enum had no method of either name before this
    if (haspayload && (wanteq || wanthash))
        for (nodelistFor(&en->nodelist, cnt, nodesp))
            if ((*nodesp)->tag == FnDclTag) {
                const char *mname = &((FnDclNode*)*nodesp)->namesym->namestr;
                if ((wanteq && strcmp(mname, "==") == 0) || (wanthash && strcmp(mname, "hash") == 0))
                    (*nodesp)->flags |= FlagDerivedBody;
            }
}

// Parse a struct, a trait or an enum. They are one node, and what tells them
// apart is in 'strflags': see the flag block in ir/inode.h.
INode *parseStruct(ParseState *parse, uint16_t strflags) {
    INsTypeNode *svtype = parse->typenode;
    StructNode *strnode;
    int isenum = (strflags & EnumType) != 0;

    // Capture the kind of type, then get next token (name)
    uint16_t tag = StructTag;
    int isunionc = lexIsToken(UnionCToken);
    lexNextToken();

    // 'trait' is a modifier on the kind rather than a kind of its own: 'struct
    // trait X' declares the abstraction of a struct, and 'trait X' by itself is
    // a synonym for it. The family a trait serves therefore comes from the kind
    // keyword, with nothing inferred and nothing extra carried on the
    // declaration -- which is what lets 'mod trait' name the abstraction of a
    // module (parseModTrait), and 'actor trait' an actor's when actors arrive.
    int isvariant = svtype && ((INode*)svtype)->tag == StructTag && (((INode*)svtype)->flags & EnumType);
    while (lexIsToken(TraitToken)) {
        // An enum's identity is its variant set, so there is no abstraction that
        // corresponds to one: anything a caller could hold behind it either is
        // that variant set, and so is the enum, or is open, and so is a trait.
        // A variant is one concrete member of such a set and has no abstraction
        // for the same reason, which is why both wear the one code.
        if (isenum)
            errorMsgLex(ErrorEnumAbstract, "An enum is concrete: its variant set is its identity. Use 'trait' for an open abstraction.");
        else if (isvariant)
            errorMsgLex(ErrorEnumAbstract, "A variant is one concrete member of its enum's set, so no abstraction corresponds to one.");
        else if (strflags & TraitType)
            errorMsgLex(ErrorDupTrait, "'trait' by itself already means 'struct trait'. Write one or the other.");
        else
            strflags |= TraitType;
        lexNextToken();
    }

    // Handle attributes
    int mustuse = 0;
    int reflect = 0;
    int arenaheld = 0;
    while (1) {
        if (lex->toktype == ArenaHeldToken) {
            // What a generated include file records of a type its package allocates into an arena
            // (shapeArenaImport): the compiler's own, so only a generated include file may carry it
            if (!parse->generated)
                errorMsgLex(ErrorHeldRecord,
                    "'@arenaheld' is what a generated include file records of a type its package allocates into an arena. It is not written in source: the compiler writes it, and reads it only in a generated include file.");
            else
                arenaheld = 1;
            lexNextToken();
            continue;
        }
        if (lex->toktype == ReflectToken) {
            // Reflection ('#fields') lists this type's private fields to code outside its module (fields.h)
            reflect = 1;
            lexNextToken();
            continue;
        }
        if (lex->toktype == OpaqueToken) {
            strflags |= OpaqueType | DeclaredOpaque;
            lexNextToken();
        }
        else if (lex->toktype == UnsizedToken) {
            // Every variant is padded out to the size of the largest by default,
            // which is what lets a value of the enum be held in a variable,
            // copied, passed and swapped in place. '@unsized' declines the
            // padding and the value semantics with it: the enum is then reached
            // only by reference. Nothing else has padding to decline.
            if (!isenum)
                errorMsgLex(ErrorBadUnsized, "'@unsized' declines an enum's padding. Only an enum pads its variants.");
            strflags &= ~SameSize;
            lexNextToken();
        }
        else if (lex->toktype == MustUseToken) {
            // A statement that drops a value of this type is warned (discard.h)
            mustuse = 1;
            lexNextToken();
        }
        else if (lex->toktype == CAttrToken) {
            // '@c' spells a symbol, and a type has none: its methods are named
            // one at a time, and its layout is not a name
            errorMsgLex(ErrorCAttr, "'@c' gives a function or a module's functions and globals C names. A type has no symbol for it to name.");
            DclInfo ignored;
            dclInfoInit(&ignored);
            parseCAttr(&ignored, 0);
        }
        else if (lex->toktype == ThreadLocalToken || lex->toktype == WorkgroupToken)
            parseStorageAttr(0);
        else
            break;
    }

    // Process struct type name, if provided.
    //
    // An unnamed type is built under the anonymous name rather than abandoned,
    // so that the block below is still parsed: leaving here would hand the
    // caller nothing to work with and drop the whole body on the parser's floor,
    // where its opening brace becomes the next global statement. Callers keep
    // such a declaration out of the module namespace, since '_' names nothing.
    int named = lexIsToken(IdentToken);
    if (!named)
        errorMsgLex(ErrorNoIdent, "Expected a name for the type");
    // core's declaration of 'str' is not a new struct but the compiler's own,
    // given its methods (stdlibAdoptStr)
    strnode = named ? stdlibAdoptStr(lex->val.ident, parse->mod) : NULL;
    if (strnode == NULL && named)
        strnode = stdlibAdoptCStr(lex->val.ident, parse->mod);
    if (strnode == NULL && named)
        strnode = stdlibAdoptArray(lex->val.ident, parse->mod);
    if (strnode != NULL) {
        // The compiler made the node before any source was read, so it holds
        // the start-up lexer; it belongs to the file that declares it, whose
        // line marks (a package's include file) say it records the package's
        // verdicts (struct.c: ShapeKeeping, shapeinfer.c: siIsRecorded)
        strnode->lexer = lex;
        strnode->srcp = lex->tokp;
        strnode->linep = lex->linep;
        strnode->linenbr = lex->linenbr;
    }
    else
        strnode = newStructNode(named ? lex->val.ident : anonName);
    strnode->tag = tag;
    strnode->flags |= strflags;
    strnode->isunionc = (uint8_t)isunionc;
    strnode->mustuse = (uint8_t)mustuse;
    strnode->reflect = (uint8_t)reflect;
    if (arenaheld)
        shapeArenaImport((INode *)strnode);
    parse->typenode = (INsTypeNode *)strnode;
    if (named)
        lexNextToken();

    uint16_t methflags = ParseMayName | ParseMayImpl | ParseMemberEnd;
    if (strnode->flags & TraitType)
        methflags |= ParseMaySig;

    // Handle if generic parameters are found. Its lifetimes are declared in
    // the same brackets, held apart: a lifetime is never instanced, so a
    // struct declaring only lifetimes is no generic. Where they are written is
    // kept for a generator method, whose struct has them too (parsegen.c)
    char *svtparms = parse->tparms, *svtparmsend = parse->tparmsend;
    parse->tparms = parse->tparmsend = NULL;
    if (isunionc && lexIsToken(LBracketToken))
        errorMsgLex(ErrorUnioncDecl, "'%s' is a 'unionc', a C-style union: it declares C's layout, so it takes no generic or lifetime parameters.",
            &strnode->namesym->namestr);
    if (lexIsToken(LBracketToken)) {
        char *tparms = lex->tokp + 1;
        Nodes *parms = parseGenericParms(parse, 1, &strnode->lifeparms, NULL);
        parse->tparms = tparms;
        parse->tparmsend = lex->prevend - 1;
        // A list cut off (1001) ends before it starts: it is written nowhere, and
        // a generator copying the text would take a negative length of it
        if (parse->tparmsend < parse->tparms)
            parse->tparms = parse->tparmsend = NULL;
        if (parse->dcltexts && parse->tparms && parse->dcltexts->tparms == NULL) {
            parse->dcltexts->tparms = parse->tparms;
            parse->dcltexts->tparmsend = parse->tparmsend;
        }
        if (parms->used > 0 || strnode->lifeparms == NULL) {
            strnode->genericinfo = newGenericInfo();
            strnode->genericinfo->parms = parms;
        }
    }
    // The struct whose fields name its lifetimes: an enum's, for its variants
    StructNode *lifeowner = isvariant ? (StructNode*)svtype : strnode;

    // A variant may pin its tag value, written where its name is so that the
    // bare-name form and the struct form read the same way
    if (isvariant)
        parseVariantTagPin(strnode);

    // Where the header ends, and where an 'is' list does: the include file
    // appends what a package's compile found of the type there (incfile.c)
    char *hdrend = lex->prevend;
    char *isend = NULL;

    // An enum may name the integer type its tag values are laid out in, which is
    // what lines the enum up with an external library's constants. It fixes the
    // tag's width, so a pinned value too large for it is refused rather than
    // silently widening the tag.
    INode *underlying = NULL;
    if (isenum && lexIsToken(ColonToken)) {
        lexNextToken();
        if (lexIsToken(IdentToken))
            underlying = parseTypeName(parse);
        else
            errorMsgLexAfter(ErrorNoType, "Expected a type after ':'");
    }

    // 'is' asserts, in the type's own declaration, that it complies with one or
    // more abstractions. It is the only subtype relationship in Cone that is
    // asserted rather than noticed, and the only way to comply with an
    // abstraction that has nothing in it to notice.
    //
    // This is the same predicate the expression 'is' applies to a value, asked of
    // a type instead: 'p is Mobile' tests at runtime because a value's variant is
    // dynamic, while 'struct Gauge is Meter' asserts at the declaration because a
    // type's relationships are fixed. The two cannot be confused, because 'is' is
    // infix in an expression and so never begins one, and no expression is parsed
    // anywhere in a type declaration's header.
    //
    // The first trait is the base: the only one that may require fields, which is
    // what makes its requirement a positional prefix at position 0. Each further
    // trait is held as a placeholder field flagged IsMixin, taken in at name
    // resolution, and must require no fields at all.
    //
    // An enum and a variant hold EVERY name that way, the first included. An enum
    // stands on nothing: it is the base of its own variants, which is what a NULL
    // 'basetrait' on an enum means throughout. A variant's base is its enum,
    // which parseAddVariant supplies. So what either names is an open trait whose
    // requirements and defaults it takes in beside that relationship, and never a
    // base. Every name in every list is checked at name resolution for being a
    // closed type, which none of them may be (structRefuseClosedIs).
    //
    // 'extends' names a CONCRETE base to enrich with methods, which is a different
    // assertion, so a type may write both clauses. They are therefore read in a
    // loop rather than as alternatives: either order, each one once.
    int sawis = 0, sawextends = 0;
    INode *firstis = NULL;
    while (lexIsToken(IsToken) || lexIsToken(ExtendsToken)) {
        if (lexIsToken(IsToken)) {
            lexNextToken();
            // 'is trust Sendable': the promise is written as one, for the whole list
            if (lexIsToken(TrustToken)) {
                strnode->vouchedis = 1;
                lexNextToken();
            }
            if (sawis++) {
                errorMsgLex(ErrorExtends, "A type names its abstractions in one 'is' list, separated by commas.");
                parseTypeName(parse);
                continue;
            }
            int nth = 0;
            // Where the list is written, for an actor (parseactor.c), which holds it apart
            if (parse->dcltexts && parse->dcltexts->istext == NULL)
                parse->dcltexts->istext = lex->tokp;
            do {
                if (nth++ > 0)
                    lexNextToken();     // the comma
                INode *named = parseTypeName(parse);  // Could be a qualified name or generic
                if (nth == 1)
                    firstis = named;
                // An entry with a condition, 'is Move if T is Move', is an
                // instance's only where its arguments meet the condition, so it
                // is held apart from the list (StructNode.condis) and is never
                // the base: what a type stands on does not vary by instance
                if (lexIsToken(IfToken)) {
                    FieldDclNode *entry = newFieldDclNode(anonName, (INode*)immPerm);
                    inodeLexCopy((INode*)entry, named);
                    entry->flags |= IsMixin | FlagMethFld;
                    entry->vtype = named;
                    entry->value = parseIsCondition(parse);
                    if (entry->value) {
                        if (strnode->condis == NULL)
                            strnode->condis = newNodes(2);
                        nodesAdd(&strnode->condis, (INode*)entry);
                    }
                    continue;
                }
                if (nth == 1 && !(isenum || isvariant)) {
                    strnode->basetrait = named;
                    continue;
                }
                // A variant is a member of its enum already, which is not an
                // abstraction it could also assert. A spelling of the enum this
                // cannot see through is refused at name resolution as a closed type.
                if (isvariant && parseNamesType(named, (StructNode*)svtype)) {
                    errorMsgNode((INode*)strnode, ErrorVariantDcl,
                        "%s is a member of the enum it is written inside; remove the 'is'.",
                        &strnode->namesym->namestr);
                    continue;
                }
                FieldDclNode *isafld = newFieldDclNode(anonName, (INode*)immPerm);
                isafld->flags |= IsMixin | FlagMethFld;
                isafld->vtype = named;
                structAddField(strnode, isafld);
            } while (lexIsToken(CommaToken));
            isend = lex->prevend;
            if (parse->dcltexts && parse->dcltexts->isend == NULL) {
                parse->dcltexts->isend = isend;
                parse->dcltexts->isnames = (uint32_t)nth;
            }
            // 'is' takes no siblings to fold from: it names abstractions, and an
            // abstraction has no value to reach a folded name through. Delegation is
            // what a field's own 'use' clause is for.
            if (parseIsFoldClause()) {
                errorMsgLex(ErrorBadFold, "'is' names abstractions and folds nothing. To delegate, declare a field of the type and write 'use' on it.");
                parseFoldClause(parse, FoldRecover);
            }
            continue;
        }
        lexNextToken();
        // An enum extending an enum adds variants to the ones its base declared,
        // which is membership in a wider set rather than enrichment. It is read
        // into 'extendsbase' -- the slot for whatever base an 'extends' names --
        // and never into 'basetrait', because 'basetrait' is what every
        // substitution walk follows and these two enums do not substitute for each
        // other in either direction (doc/manual/guide-enums.html, compiler/c/doc/nodes/struct.md).
        if (isenum) {
            if (sawextends++)
                errorMsgLex(ErrorExtends, "An enum extends one enum.");
            strnode->extendsbase = parseTypeName(parse);
            continue;
        }
        // A trait is an abstraction: it states requirements and holds no value, so
        // there is nothing of it to enrich. What a trait asserts about another
        // abstraction is conformance, which is 'is'.
        if (strflags & TraitType) {
            errorMsgLex(ErrorExtends, "A trait is an abstraction, so there is nothing of it to enrich. To assert conformance to another abstraction, write 'is'.");
            parseTypeName(parse);
            continue;
        }
        if (sawextends++) {
            errorMsgLex(ErrorExtends, "A type enriches one concrete base.");
            parseTypeName(parse);
            continue;
        }
        strnode->extendsbase = parseTypeName(parse);
    }

    // An enum that extends another takes its base's abstractions with the variants
    // it copies from there: those copies already answer everything the base is,
    // and were written against the base with no body of their own to meet a new
    // requirement in. So an 'is' belongs on the base, whose variants come along,
    // or on a variant this enum declares, which may name its own. It is the same
    // reason a macro or a requirement is refused in such an enum's body. A struct
    // may write both clauses because it owns what its 'extends' copies in; an
    // extension does not own the variants it copies.
    if (isenum && firstis && strnode->extendsbase)
        errorMsgNode(firstis, ErrorEnumExtends,
            "%s extends an enum, and takes its base's abstractions with the variants it copies from there: an 'is' belongs on the enum it extends, or on a variant declared here.",
            &strnode->namesym->namestr);

    // An extension's discriminant is its base's: the type node is shared with the
    // base and every variant, so the integer type it is laid out in was settled there
    if (isenum && underlying && strnode->extendsbase) {
        errorMsgNode(underlying, ErrorEnumExtends,
            "%s takes its base's discriminant, so the integer type its tag values are laid out in is declared on the enum it extends.",
            &strnode->namesym->namestr);
        underlying = NULL;
    }

    // A generic type's constraints, just before its block: requirements its
    // arguments must meet for an instance to exist at all; and the order
    // among the lifetimes it declares
    if (lexIsToken(WhereToken)) {
        INode *whereat = (INode*)newNameUseNode(anonName);
        Nodes *ignored = NULL;
        parseWhere(parse, strnode->genericinfo ? &strnode->genericinfo->where : &ignored,
            strnode->lifeparms ? &strnode->lifeparms->order : NULL, 0);
        if (ignored)
            errorMsgNode(whereat, ErrorWhereNoParms, "%s has no type parameters, so a 'where' clause has nothing to constrain.",
                &strnode->namesym->namestr);
    }

    // If block has been provided, process field or method definitions
    StructItems items;
    items.strnode = strnode;
    items.isenum = isenum;
    items.lifeowner = lifeowner;
    items.methflags = methflags;
    items.fieldnbr = 0;
    items.priortag = NULL;
    items.hasEnumFld = 0;
    items.inloop = 0;
    // 'struct S trust { ... }', after the header: covers the methods written in
    // the body. A trait's and an enum's are not built
    char *trustkw = NULL;
    if (lexIsToken(TrustToken)) {
        if ((strflags & TraitType) || isenum || isvariant)
            errorMsgLex(ErrorTrustPlace,
                "'trust' on a whole type is written on a struct. A trait, an enum and a variant take none: write it on the methods that need it, after their signatures.");
        else
            trustkw = lex->tokp;
        lexNextToken();
    }
    if (parseHasBlock()) {
        parseBlockStart();
        parse->vouching += trustkw != NULL;
        parseStructItems(parse, &items);
        parse->vouching -= trustkw != NULL;
        if (trustkw)
            trustAddRange(trustkw, lex->prevend);
        if (isenum && !isvariant)
            parseEnumSupply(parse, &items);
    }
    else {
        if (trustkw)
            errorMsgLex(ErrorTrustPlace, "'trust' after a struct's header covers its body, and this struct has none.");
        parseEndOfStatement();
    }
    int hasEnumFld = items.hasEnumFld;

    // An enum's identity is its variant set, so an enum with no variants names
    // nothing a value of it could be and nothing a match could account for. An
    // extension that adds none is a second name for its base rather than the
    // wider set it was written to be, which is its own mistake to name.
    if (isenum && !(strnode->flags & HasTagField)) {
        if (strnode->extendsbase)
            // At the declaration's own name: the block that should have held a
            // variant has ended, so the lexer is on whatever follows it
            errorMsgNode((INode*)strnode, ErrorEnumExtends,
                "%s extends an enum and adds no variant, which makes it a second name for the same set rather than a wider one.",
                &strnode->namesym->namestr);
        else
            errorMsgLex(ErrorNoVariants, "An enum declares its variants: an empty one has no value it could hold.");
    }

    if (isenum)
        parseCheckTypeVariants(strnode);

    // The tag field belongs to the closed-variant machinery: it is the
    // discriminant a match on a plain reference reads to pick the variant, and
    // only an enum -- whose variants are all declared inside it -- can assign
    // each variant a value. A trait is open, so its implementers may be extended
    // by another module and no value could be unique: there is nothing to
    // synthesize, and dispatch and narrowing go through a virtual reference
    // instead (doc/manual/mod-substitution.html#virtref). One is inserted here unless the enum
    // placed its own, which the walk above has already marked.
    //
    // An extension has no discriminant of its own to place or synthesize: its
    // base's arrives with the fields name resolution splices in, so the copies of
    // the base's variants and the variants it adds read one discriminant type.
    if ((strnode->flags & HasTagField) && !hasEnumFld && !(isenum && strnode->extendsbase)) {
        FieldDclNode *fldnode = newFieldDclNode(anonName, (INode*)immPerm);
        fldnode->vtype = (INode*)newEnumNode();
        fldnode->flags |= IsTagField;
        nodelistInsert(&strnode->fields, 0, (INode*)fldnode);
    }

    // The declared integer type belongs to the discriminant, wherever it sits
    if (underlying) {
        INode **nodesp;
        uint32_t cnt;
        int found = 0;
        for (nodelistFor(&strnode->fields, cnt, nodesp)) {
            if ((*nodesp)->flags & IsTagField) {
                ((EnumNode*)((FieldDclNode*)*nodesp)->vtype)->underlying = underlying;
                found = 1;
            }
        }
        if (!found)
            errorMsgNode(underlying, ErrorInvType, "An integer type here lays out the enum's tag values, and this enum has no variants to number.");
    }

    // The lifetimes its fields name, its variants' too, are settled once they
    // are all read: a variant declares none of its own
    if (isvariant && strnode->lifeparms) {
        errorMsgNode((INode*)strnode, ErrorVariantDcl, "%s takes its enum's lifetimes; it may not declare its own.",
            &strnode->namesym->namestr);
        strnode->lifeparms = NULL;
    }
    if (!isvariant)
        lifeStructDeclare(strnode);

    parse->typenode = svtype;
    parse->tparms = svtparms;
    parse->tparmsend = svtparmsend;
    parse->hdrendp = hdrend;
    parse->isendp = isend;
    return (INode*)strnode;
}

// A method's parameter written without a type is Self, and so is what a
// reference written without its pointee ('self: &') points to. The inferred
// name is placed where the lexer is, or, given 'at', there.
static void parseParmInferSelf(ParseState *parse, VarDclNode *parm, INode *at) {
    if (!parse->typenode)
        return;
    INode **typep = NULL;
    if (parm->vtype == unknownType)
        typep = &parm->vtype;
    else if (parm->vtype && parm->vtype->tag == RefTag &&((RefNode *)parm->vtype)->vtexp == unknownType)
        typep = &((RefNode *)parm->vtype)->vtexp;
    if (typep == NULL)
        return;
    *typep = (INode*)newNameUseNode(selfTypeName);
    if (at)
        inodeLexCopy(*typep, at);
}

// Set while parseFnBound reads a signature, for the parseFnSig it calls
static int parseInFnBound = 0;

// Parse a function signature written bare, with the lexer on its 'fn': what a
// generic bound or a 'where' clause says a type parameter has, 'F: fn(a: &T, b: &T) i32'.
// It is read as the type after '&fn' is, a signature with no body, whose
// parameters may be named or only typed. Inside the brackets or the clause a
// comma after its return type ends the signature, as in a parameter list, and a
// '+' after it joins the next bound. The text it was written as is kept, for
// the messages that name it.
INode *parseFnBound(ParseState *parse) {
    char *startp = lex->tokp;
    lexNextToken();
    if (lexIsToken(IdentToken)) {
        errorMsgLex(WarnName, "Unnecessary function name is ignored");
        lexNextToken();
    }
    int svinlist = parse->inlist;
    int svisgen = parse->isgen;
    GenSig svgensig = parse->gensig;
    parse->inlist = 1;
    parseInFnBound = 1;
    INode *sig = parseFnSig(parse, 1);
    parseInFnBound = 0;
    parseFnSigSettle(parse, (FnSigNode*)sig, 1);
    parse->inlist = svinlist;
    parse->isgen = svisgen;
    parse->gensig = svgensig;
    ((FnSigNode*)sig)->spelled = nametblFind(startp, (size_t)(lex->prevend - startp));
    return sig;
}

// The step of a two-way generator, 'fn(x: T)' after 'yields', with the lexer on
// 'fn': one parameter, named, whose input each call of the generator's 'next'
// carries. Where its name and its type are written is kept for the declarations
// the generator stands for (parsegen.c)
void parseGenStepParm(ParseState *parse, GenSig *gensig) {
    const char *why = "A two-way generator's step is written 'yields fn(x: T) Y': one named parameter, which each call of 'next' fills, and the type each call gives back.";
    lexNextToken(); // Skip past 'fn'
    if (!lexIsToken(LParenToken)) {
        errorMsgLex(ErrorGenForm, "%s", why);
        return;
    }
    lexNextToken();
    if (!lexIsToken(IdentToken)) {
        errorMsgLex(ErrorGenForm, "%s", why);
        parseSkipToNextStmt();
        return;
    }
    gensig->stepname = lex->val.ident;
    lexNextToken();
    if (!lexIsToken(ColonToken)) {
        errorMsgLex(ErrorGenForm, "%s", why);
        parseSkipToNextStmt();
        return;
    }
    lexNextToken();
    gensig->steptype = lex->tokp;
    int svinlist = parse->inlist;
    parse->inlist = 1;
    parseType(parse);
    parse->inlist = svinlist;
    gensig->steptypeend = lex->prevend;
    if (!lexIsToken(RParenToken)) {
        errorMsgLex(ErrorGenForm, "%s", why);
        // Pass over the rest of the list, so the yielded type and body are read
        while (!lexIsToken(RParenToken) && !lexIsToken(LCurlyToken) && !lexIsToken(EofToken))
            lexNextToken();
        if (!lexIsToken(RParenToken))
            return;
    }
    lexNextToken();
}

// Parse a function's type signature.
//
// 'reftype' is set for the signature after '&fn', which is a function-reference
// type unless a body follows it, when it is an anonymous function's. A
// function-reference type's parameter may be written as its type alone, with no
// name: '&fn(u32) u32'. A parameter that opens with a type rather than a name
// is read that way here, and so is a name followed by '.' or by type arguments
// ('geomath.Vec3', 'List[i32]'). A lone name ('&fn(Vec3) f32') reads as a name
// until parseFnSigSettle knows whether a body follows.
//
// Several return types are separated by commas, 'fn ceil(x: i32) i32, i32',
// only where the signature is not inside a list (ParseState.inlist). Inside
// one, a parameter list above all, the comma after a return type continues the
// list: '(f &fn(u32) u32, x u32)' is two parameters.
INode *parseFnSig(ParseState *parse, int reftype) {
    FnSigNode *fnsig;
    uint16_t parmnbr = 0;
    uint16_t parseflags = ParseMaySig | ParseMayImpl | ParseInList;

    // A signature written bare as a generic bound (parseFnBound) ends before a
    // '+' that joins the next bound; a '+' is not the start of its return type.
    // Only this signature is read so: those in its parameters are not.
    int atbound = parseInFnBound;
    parseInFnBound = 0;

    // Set up memory block for the function's type signature
    fnsig = newFnSigNode();

    // A parameter's type is bounded by the parentheses around it, so a '{'
    // there opens no enclosing block, whoever this signature belongs to.
    int svinrettype = parse->inrettype;
    parse->inrettype = 0;
    // Its parameters' and result's types may name lifetimes of its own, even
    // where it is the type of a struct's field
    FnSigNode *svlifesig = parse->lifesig;
    parse->lifesig = fnsig;
    StructNode *svlifestruct = parse->lifestruct;
    parse->lifestruct = NULL;
    // Whether this signature is itself inside a list, which decides below
    // whether a comma after its return type is its own
    int svinlist = parse->inlist;

    // Where the parameter list is written, which a generator copies (parsegen.c)
    GenSig gensig;
    int isgen = 0;
    memset(&gensig, 0, sizeof(gensig));
    gensig.parms = lex->tokp;

    // Process parameter declarations
    if (lexIsToken(LParenToken)) {
        lexNextToken();
        parse->inlist = 1;
        while (lexIsDclStart() || lexIsToken(IdentToken) || (reftype && parseIsTypeStart())) {
            VarDclNode *parm;
            if (reftype && !lexIsDclStart() && (!lexIsToken(IdentToken) || lexIdentOpensType())) {
                // An unnamed parameter: its type alone
                parm = newVarDclNode(anonName, VarDclTag, (INode*)immPerm);
                parm->vtype = parseType(parse);
            }
            else {
                parm = parseVarDcl(parse, immPerm, parseflags);
                if (parse->dcltexts)
                    parseDclText(parse, (INode*)parm, parse->typep, parse->typeendp,
                        parse->bodyp ? parse->bodyp + 1 : NULL, parse->bodyendp);
            }
            parm->flowtempflags |= VarInitialized;   // parameter vars always start with a valid value
            // Do special inference if function is a type's method. A '&fn'
            // signature's waits for parseFnSigSettle, since a lone name there
            // may turn out to be a type.
            if (!reftype)
                parseParmInferSelf(parse, parm, NULL);
            // Add parameter to function's parm list
            parm->scope = 1;
            parm->index = parmnbr++;
            if (parm->value)
                parseflags = ParseMayImpl | ParseInList; // force remaining parms to specify default
            nodesAdd(&fnsig->parms, (INode*)parm);
            if (!lexIsToken(CommaToken))
                break;
            lexNextToken();
        }
        parse->inlist = svinlist;
        parseCloseTok(RParenToken);
    }
    else
        errorMsgLex(ErrorNoLParen, "Expected left parenthesis for parameter declarations");
    gensig.parmsend = lex->prevend;

    // Parse return type info - turn into void if none specified.
    // A '{' after the return type opens the body of the function being
    // declared, so nothing read here may claim it as its own.
    parse->inrettype = 1;
    char *rettypep = lex->tokp;
    // 'yields T' after the parameters makes the function a generator, and T is
    // what it hands its caller one at a time (parsegen.c). The word is
    // contextual: a name everywhere else
    if (!reftype && lexIsToken(IdentToken) && lex->val.ident == yieldsName) {
        lexNextToken();
        // 'yields fn(x: T) Y' is a two-way generator: each call of its 'next'
        // passes an input, which the body reads as 'x'
        if (lexIsToken(FnToken))
            parseGenStepParm(parse, &gensig);
        gensig.ytype = lex->tokp;
        fnsig->rettype = parseType(parse);
        gensig.ytypeend = lex->prevend;
        if (fnsig->rettype == unknownType) {
            errorMsgLex(ErrorInvType, "Expected the type a generator yields after 'yields', as in 'fn walk(t: &Tree) yields &Node'.");
            fnsig->rettype = (INode*)newVoidNode();
            inodeLexCopy(fnsig->rettype, (INode*)fnsig);
        }
        else
            isgen = 1;
        // 'yields T ends E': the generator ends with a value of type E
        if (isgen && lexIsToken(IdentToken) && lex->val.ident == endsName) {
            lexNextToken();
            gensig.etype = lex->tokp;
            INode *etype = parseType(parse);
            gensig.etypeend = lex->prevend;
            if (etype == unknownType) {
                errorMsgLex(ErrorInvType, "Expected the type of the value a generator ends with after 'ends', as in 'yields u8 ends u64'.");
                gensig.etype = NULL;
            }
        }
    }
    // (a generator's 'yields' type is no return type: the generator's body ends in a ';')
    // A '+' and a marker's name after the parameters of a function-reference type,
    // '&<fn(x: i32) + ShapeKeeping', joins the marker to the reference (parseRefBounds);
    // it does not begin a return type
    else if (!(atbound && lexIsToken(PlusToken))
            && !(reftype && lexIsToken(PlusToken)
                && (lexNextIsWord("Sendable") || lexNextIsWord("Shareable") || lexNextIsWord("ShapeKeeping")))
            && (fnsig->rettype = parseType(parse)) != unknownType) {
        fnsig->retwritten = 1;
        // Handle multiple return types: 'fn ceil(x: i32) i32, i32'. Inside a
        // list -- a parameter list, a tuple, arguments -- the comma continues
        // the list instead, so a signature there returning several values
        // parenthesises them: 'apply(f &fn(u32) (u32, u32), x u32)'.
        if (!parse->inlist && lexIsToken(CommaToken)) {
            TupleNode *rettype = newTupleNode(4);
            nodesAdd(&rettype->elems, fnsig->rettype);
            while (lexIsToken(CommaToken)) {
                lexNextToken();
                nodesAdd(&rettype->elems, parseTypeReq(parse, "','"));
            }
            fnsig->rettype = (INode*)rettype;
        }
        // An actor's behaviour returning a value: the text its type is written
        // with, for the handle's method that stores its future (parseactor.c)
        if (parse->dcltexts && !reftype)
            parseDclText(parse, (INode*)fnsig, rettypep, lex->prevend, NULL, NULL);
    }
    else {
        fnsig->rettype = (INode*)newVoidNode();
        inodeLexCopy(fnsig->rettype, (INode*)fnsig);  // Make invisible void show up in error msg
    }
    parse->inrettype = svinrettype;
    parse->lifesig = svlifesig;
    parse->lifestruct = svlifestruct;
    parse->isgen = isgen;
    parse->gensig = gensig;

    return (INode*)fnsig;
}

// Settle the parameters of a signature parseFnSig read after '&fn', once it is
// known whether a body follows. Without one, it is a function-reference type, and
// a parameter written as a lone name with no default is an unnamed parameter of
// the type that name names. With one, it is an anonymous function's, whose
// parameters its body refers to by name: a lone name stays a parameter's name,
// typed as any function's parameter is, and a parameter written as its type
// alone is reported.
void parseFnSigSettle(ParseState *parse, FnSigNode *sig, int istype) {
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(sig->parms, cnt, nodesp)) {
        VarDclNode *parm = (VarDclNode*)*nodesp;
        if (istype) {
            if (parm->namesym != anonName && parm->vtype == unknownType && parm->value == NULL) {
                NameUseNode *type = newNameUseNode(parm->namesym);
                inodeLexCopy((INode*)type, (INode*)parm);
                parm->vtype = (INode*)type;
                parm->namesym = anonName;
            }
        }
        else if (parm->namesym == anonName)
            errorMsgNode(parm->vtype, ErrorNoIdent,
                "A parameter of a function with a body needs a name before its type. Only a function-reference type, '&fn' with no body, may leave its parameters unnamed.");
        else
            parseParmInferSelf(parse, parm, (INode*)parm);
    }
}

// Parse an alias statement: 'alias Name = target;'.
//
// An alias is a name in the module's namespace standing for what another
// expression names, with a local spelling and a visibility of its own. It is
// the same binding record a fold makes, with a type expression as the target
// instead of a member name. The target is read as a type expression, the only
// target built; the statement's shape, a name, '=' and an expression resolved
// at compile time, is the one every target takes.
//
// A missing '=' is reported where it belongs, after the name, and the target
// is still read when one follows, so the statement ends where it was written.
AliasDclNode *parseAlias(ParseState *parse) {
    lexNextToken();
    if (!lexIsToken(IdentToken)) {
        errorMsgLex(ErrorNoIdent, "Expected a name for the alias");
        return NULL;
    }
    AliasDclNode *newnode = newTypeAliasDclNode(lex->val.ident, NULL);
    lexNextToken();
    // 'alias Name[T: Bound] = Target[T];': type parameters, written as a generic type's are
    // and expanded at each use (genericAliasExpand), so the alias is pure shorthand
    if (lexIsToken(LBracketToken)) {
        Nodes *parms = parseGenericParms(parse, 1, NULL, NULL);
        if (parms->used > 0) {
            newnode->genericinfo = newGenericInfo();
            newnode->genericinfo->parms = parms;
        }
    }
    if (lexIsToken(AssgnToken)) {
        lexNextToken();
        // A callable's type, 'alias Profile = fn(u f32) f32;', which '&<Profile' and 'Uni[Profile]' name
        if (lexIsToken(FnToken))
            newnode->target = parseFnBound(parse);
        else
            newnode->target = parseTypeReq(parse, "'='");
    }
    else {
        errorMsgLexAfter(ErrorAliasEq, "Expected '=' after the alias's name: an alias is written 'alias Name = type;'");
        newnode->target = parseType(parse);
    }
    parseEndOfStatement();
    return newnode;
}

// Parse a type expression. Return unknownType if none found.
INode* parseType(ParseState *parse) {
    // The parsing logic for value expressions also works for types (although overkill).
    // Inside a type, '&new' is the initializer's permission rather than a borrow
    // of a construction (parseAmper).
    if (!parseIsTypeStart())
        return unknownType;
    int svintype = parse->intype;
    parse->intype = 1;
    INode *type = parsePrefix(parse);
    parse->intype = svintype;
    return type;
}

// Is the lexer on a token that may begin a type expression?
int parseIsTypeStart() {
    switch (lex->toktype) {
    case IdentToken:    // type identifier (or generic)
    case MetaVarToken:  // a meta variable standing for a type ('#each #T in (i32, f64)')
    case VoidToken:     // void
    case QuesToken:     // Optional type sugar
    case LBracketToken: // Array
    case LParenToken:   // Tuple

    // References and pointers
    case AmperToken:
    case ArrayRefToken:
    case VirtRefToken:
    case PlusToken:
    case PlusArrayRefToken:
    case PlusVirtRefToken:
    case StarToken:
        return 1;
    default:
        return 0;
    }
}

// Parse a type expression where the grammar requires one, as after 'as'. No
// type there is reported just after the token that asked for it,
// naming that token; the unknown type returned is never read, because a parse
// error keeps analysis from running.
INode *parseTypeReq(ParseState *parse, char *after) {
    INode *type = parseType(parse);
    if (type == unknownType)
        errorMsgLexAfter(ErrorNoType, "Expected a type after %s", after);
    return type;
}
