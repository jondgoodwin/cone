/** Parse expressions
 * @file
 *
 * The parser translates the lexer's tokens into IR nodes
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "parser.h"
#include "../ir/ir.h"
#include "../ir/nametbl.h"
#include "../shared/memory.h"
#include "../shared/error.h"
#include "lexer.h"

#include <stdio.h>
#include <assert.h>
#include <string.h>

// Parse a name use: one identifier, bound to nothing until name resolution.
// A path through namespaces is written with periods and parses as a chain of
// member accesses, which fnCallNameRes collapses once it knows what the base
// name is. Every caller has already established that a name is here.
INode *parseNameUse(ParseState *parse) {
    NameUseNode *nameuse = newNameUseNode(NULL);
    if (lexIsToken(IdentToken)) {
        nameuse->namesym = lex->val.ident;
        lexNextToken();
        // In a generator method's body 'self' and 'Self' mean the receiver and
        // the type, which the generator's struct holds and is not
        if (parse->genctx && (parse->genctx->recv || parse->genctx->type))
            return parseGenName(parse, nameuse);
    }
    else
        errorMsgLex(ErrorNoVar, "Missing variable name");
    return (INode*)nameuse;
}

static INode *parseContentsAfter(ParseState *parse, INode *node);

// Parse an array literal. '[n; x]', the retired fill literal, is still read
// here, so that name resolution can tell its two spellings apart: a type for x
// is the old array type, a value the old fill (arrayNameRes).
INode *parseArrayLit(ParseState *parse) {
    ArrayNode *array = newArrayNode();
    lexNextToken();
    int svinlist = parse->inlist;
    parse->inlist = 1;

    // '[]' lists nothing: an empty array, whose element type its expected type
    // supplies (arrayLitTypeCheck)
    if (lexIsToken(RBracketToken)) {
        parse->inlist = svinlist;
        lexNextToken();
        return (INode *)array;
    }

    // Gather comma-separated expressions that are likely elements or element type
    while (1) {
        nodesAdd(&array->elems, parseContentsAfter(parse, parseSimpleExpr(parse)));
        if (!lexIsToken(CommaToken))
            break;
        lexNextToken();
    }

    // Semi-colon signals we had dimensions instead, swap and then get elements
    if (lexIsToken(SemiToken)) {
        lexNextToken();
        Nodes *elems = array->dimens;
        array->dimens = array->elems;
        while (1) {
            nodesAdd(&elems, parseSimpleExpr(parse));
            if (!lexIsToken(CommaToken))
                break;
            lexNextToken();
        };
        array->elems = elems;
    }
    parse->inlist = svinlist;
    parseCloseTok(RBracketToken);

    return (INode *)array;
}

static Nodes *parseIndexArgs(ParseState *parse, FnCallNode *fncall);
Nodes *parseArgs(ParseState *parse);

// Parse a construction written with 'new': 'new a[Node](1)', in the dynamic
// region a, or 'trynew Rc[mut, Node](1)'. After the word comes a name, a path
// through namespaces ('geomath.Vec3') and type arguments or the type made in the
// region in brackets ('Pair[i32, f32]', 'a[Node]'), then in parentheses the
// arguments the type's 'init' takes, which may be left off when there are none;
// every '.' and '[' before the parentheses belongs to the name, and the suffixes
// after them apply to the value constructed. A type's construction is its name
// with parentheses, 'Point(1, 2)', an ordinary call until name resolution marks
// it (fnCallConstructNameRes), which also refuses 'new' before a type. Type
// check selects the 'init' (typeLitNewCheck). A managed reference type,
// 'Rc[mut, Node](1)' or an alias of one, allocates in its region, the
// parentheses carrying the value's 'init' arguments.
//
// 'trynew Rc[mut, Node](1)' is an allocation that may fail, giving an Option
// of the reference. It is parsed as '?' is, an Option around the construction,
// which name resolution takes apart once 'Option' is bound
// (allocateQuesNameRes).
INode *parseNew(ParseState *parse) {
    FnCallNode *ctor = newFnCallNode(NULL, 0);
    ctor->flags |= FlagNew;
    FnCallNode *opttype = NULL;
    if (lexIsToken(TrynewToken)) {
        ctor->flags |= FlagTryNew;
        opttype = newFnCallNode((INode*)newNameUseNode(optionName), 1);
        opttype->tag = QuesTag;
        nodesAdd(&opttype->args, (INode*)ctor);
    }
    lexNextToken();
    if (!lexIsToken(IdentToken))
        errorMsgLex(ErrorBadTerm, "Expected the dynamic region after 'new': 'new a[Node](1)'");
    INode *type = parseNameUse(parse);
    while (1) {
        if (lexIsToken(DotToken)) {
            FnCallNode *path = newFnCallNode(type, 0);
            lexNextToken();
            if (lexIsToken(IdentToken))
                path->methfld = (INode*)newMemberUseNode(lex->val.ident);
            else
                errorMsgLex(ErrorNoMbr, "Expected a name after '.' in the type to construct");
            lexNextToken();
            type = (INode*)path;
        }
        else if (lexIsToken(LBracketToken)) {
            FnCallNode *inst = newFnCallNode(type, 0);
            inst->flags |= FlagIndex;
            inst->args = parseIndexArgs(parse, inst);
            type = (INode*)inst;
        }
        else
            break;
    }
    ctor->objfn = type;
    ctor->args = lexIsToken(LParenToken) ? parseArgs(parse) : newNodes(2);
    return opttype ? (INode*)opttype : (INode*)ctor;
}

static INode *parseEntries(ParseState *parse);
static void parseEntryNest(INode *entries, uint16_t nest);
INode *parseAssignFrom(ParseState *parse, INode *lval);

// The pieces of the interpolated string the lexer is on, `$"moved {n} files"`: its
// text parts as string literals and each brace's expression, read by the ordinary
// expression parser with a lexer of its own set over the brace's source (so an
// error in it points at its real line and column). The lexer is left on the
// string. A string with nothing in it has the one empty literal.
static Nodes *parseInterpPieces(ParseState *parse) {
    InterpLit *lit = lex->val.interp;
    Nodes *pieces = newNodes(lit->nparts ? lit->nparts : 1);
    int svparen = parse->entryparen;
    int svlist = parse->inlist;
    parse->entryparen = 0;
    parse->inlist = 0;
    for (uint32_t i = 0; i < lit->nparts; ++i) {
        InterpPart *part = &lit->parts[i];
        if (part->exprp == NULL) {
            nodesAdd(&pieces, (INode*)newSLitNode(part->text, part->len));
            continue;
        }
        Lexer *sub = (Lexer*)memAllocBlk(sizeof(Lexer));
        *sub = *lex;
        sub->srcp = sub->tokp = sub->prevend = part->exprp;
        sub->linep = sub->prevlinep = part->linep;
        sub->linenbr = sub->prevlinenbr = part->linenbr;
        sub->interpstart = part->exprp;
        sub->interpend = part->exprend;
        int errs = errors;
        lexPush(sub);
        INode *piece = parseSimpleExpr(parse);
        if (!(lexIsToken(RCurlyToken) && lex->tokp == part->exprend) && errors == errs)
            errorMsgLex(ErrorInterpExpr, "An interpolation's braces hold one expression, but this does not belong to it. Options (a width, a precision) are wrappers around the value, as in `{fixed(x, 2)}`.");
        lexPop();
        nodesAdd(&pieces, piece);
    }
    if (pieces->used == 0)
        nodesAdd(&pieces, (INode*)newSLitNode("", 0));
    parse->entryparen = svparen;
    parse->inlist = svlist;
    return pieces;
}

// One entry for a list of pieces: the piece, or the pieces as a parenthesized list
static INode *parseInterpEntry(Nodes *pieces) {
    if (pieces->used == 1)
        return nodesGet(pieces, 0);
    TupleNode *tuple = newTupleNode(pieces->used);
    INode *first = nodesGet(pieces, 0);
    if (first)
        inodeLexCopy((INode*)tuple, first);
    for (uint32_t i = 0; i < pieces->used; ++i)
        nodesAdd(&tuple->elems, nodesGet(pieces, i));
    return (INode*)tuple;
}

// Is the interpolated string the lexer is on a whole entry of a `<-` list, so
// its pieces are entries of the list (`sink <- $"a {n}"` is `sink <- "a ", n`)?
static int parseInterpIsEntry() {
    return lexIsToken(InterpToken) && lexInterpEndsEntry();
}

// An interpolated string anywhere else is a String, `String() <- pieces`. The
// name String is looked up where the string is written: it comes from collections.
static INode *parseInterpString(ParseState *parse) {
    Nodes *pieces = parseInterpPieces(parse);
    NameUseNode *str = newNameUseNode(nametblFind("String", 6));
    str->flags |= FlagInterpString;
    FnCallNode *ctor = newFnCallNode((INode*)str, 2);
    FnCallNode *append = newFnCallOpname((INode*)ctor, lessDashName, 2);
    append->flags |= FlagOpAssgn | FlagLvalOp;
    INode *entries = parseInterpEntry(pieces);
    parseEntryNest(entries, 2);
    nodesAdd(&append->args, entries);
    lexNextToken();
    return (INode*)append;
}

// The body of a closure written 'x => body': one expression, or a block. An
// expression is the block's one statement, whose value the closure returns.
static INode *parseClosureArrowBody(ParseState *parse) {
    int svinlist = parse->inlist;
    GenCtx *svgenctx = parse->genctx;
    int svgenoperand = parse->genoperand;
    int svtrydepth = parse->trydepth;
    parse->genctx = NULL;
    parse->genoperand = 0;
    parse->trydepth = 0;
    // One expression, which may be a change ('n => total += n'): a comma
    // after it belongs to the list the closure is written in
    INode *body = parseAssignFrom(parse, parseSimpleExpr(parse));
    parse->inlist = svinlist;
    parse->genctx = svgenctx;
    parse->genoperand = svgenoperand;
    parse->trydepth = svtrydepth;
    if (body == NULL)
        body = (INode*)newNilLitNode();
    if (body->tag == BlockTag)
        return body;
    BlockNode *blk = newBlockNode();
    inodeLexCopy((INode*)blk, body);
    if (blk->stmts == NULL)
        blk->stmts = newNodes(2);
    nodesAdd(&blk->stmts, body);
    return (INode*)blk;
}

// A closure in the short form, 'x => x * 2' or '(a, b) => a < b', with the
// lexer on the '=>'. 'names' holds the parameters' names, uses that name
// resolution never sees: the short form's parameters take their types from the
// signature the closure is given to.
static INode *parseClosureArrow(ParseState *parse, Nodes *names, INode *at) {
    ClosureNode *clo = newClosureNode();
    inodeLexCopy((INode*)clo, at);
    clo->isarrow = 1;
    INode **namep;
    uint32_t cnt;
    uint16_t parmnbr = 0;
    if (names) {
        for (nodesFor(names, cnt, namep)) {
            if (!isNameUseNode(*namep)) {
                errorMsgNode(*namep, ErrorClosureForm,
                    "The short form of a closure takes parameter names only, 'x => x * 2'. A parameter with a type is written in the full form, 'fn (x: i32) i32 { x * 2; }'.");
                continue;
            }
            VarDclNode *parm = newVarDclNode(((NameUseNode*)*namep)->namesym, VarDclTag, (INode*)immPerm);
            inodeLexCopy((INode*)parm, *namep);
            parm->flowtempflags |= VarInitialized;
            parm->scope = 1;
            parm->index = parmnbr++;
            nodesAdd(&clo->sig->parms, (INode*)parm);
        }
    }
    lexNextToken();   // past the '=>'
    clo->body = parseClosureArrowBody(parse);
    return (INode*)clo;
}

// A closure in the full form, with the lexer on its 'fn':
//   fn (u f32) [ribs, var n = 0] f32 { ... }
// Parameters, then an optional state list in brackets (a bracket never starts a
// type), an optional return type and the block. A parameter's type, and the
// return type, are left out where the signature the closure is given to
// supplies them.
// 'yields T' (or 'yields fn(x: In) T') in the return type's place makes it an
// inline generator, 'async fn' one whose body may 'await' ('isasync'): it takes
// no parameter but a two-way one's step.
static INode *parseClosureFn(ParseState *parse, int isasync) {
    ClosureNode *clo = newClosureNode();
    GenSig gensig;
    memset(&gensig, 0, sizeof(gensig));
    int isgen = 0;
    lexNextToken();   // past 'fn'
    if (lexIsToken(IdentToken)) {
        errorMsgLex(WarnName, "Unnecessary function name is ignored");
        lexNextToken();
    }
    int svinlist = parse->inlist;
    if (!lexIsToken(LParenToken))
        errorMsgLex(ErrorNoLParen, "Expected left parenthesis for the closure's parameters");
    else {
        lexNextToken();
        parse->inlist = 1;
        uint16_t parmnbr = 0;
        uint16_t parseflags = ParseMaySig | ParseMayImpl | ParseInList;
        while (lexIsDclStart() || lexIsToken(IdentToken)) {
            VarDclNode *parm = parseVarDcl(parse, immPerm, parseflags);
            parm->flowtempflags |= VarInitialized;
            parm->scope = 1;
            parm->index = parmnbr++;
            if (parm->value)
                parseflags = ParseMayImpl | ParseInList;
            nodesAdd(&clo->sig->parms, (INode*)parm);
            if (!lexIsToken(CommaToken))
                break;
            lexNextToken();
        }
        parse->inlist = svinlist;
        parseCloseTok(RParenToken);
    }

    // The state list: entries that are fields of the closure, each with the
    // value it starts from. An entry without one starts from the variable of
    // the same name in the code around.
    if (lexIsToken(LBracketToken)) {
        lexNextToken();
        parse->inlist = 1;
        while (!lexIsToken(RBracketToken) && !lexIsToken(EofToken)) {
            INode *perm = parseDclPerm(immPerm);
            if (!lexIsToken(IdentToken)) {
                errorMsgLex(ErrorNoIdent, "Expected a name in the closure's state list: '[ribs, var n = 0]'");
                while (!lexIsToken(RBracketToken) && !lexIsToken(LCurlyToken) && !lexIsToken(EofToken))
                    lexNextToken();
                break;
            }
            VarDclNode *ent = newVarDclNode(lex->val.ident, VarDclTag, perm);
            lexNextToken();
            if (lexIsToken(AssgnToken)) {
                lexNextToken();
                ent->value = parseSimpleExpr(parse);
            }
            else {
                NameUseNode *same = newNameUseNode(ent->namesym);
                inodeLexCopy((INode*)same, (INode*)ent);
                ent->value = (INode*)same;
            }
            ent->scope = 1;
            ent->flowtempflags |= VarInitialized;
            nodesAdd(&clo->state, (INode*)ent);
            if (!lexIsToken(CommaToken))
                break;
            lexNextToken();
        }
        parse->inlist = svinlist;
        parseCloseTok(RBracketToken);
    }

    // The return type, if one is written: a '{' opens the body. Or 'yields'
    int svinrettype = parse->inrettype;
    parse->inrettype = 1;
    if (lexIsToken(IdentToken) && lex->val.ident == yieldsName) {
        lexNextToken();
        if (clo->sig->parms->used > 0)
            errorMsgNode((INode*)nodesGet(clo->sig->parms, 0), ErrorGenForm,
                "A closure written with 'yields' is an iterator, walked and not called, so it takes no parameters: put what it starts from in its state list, 'fn () [i = from] yields T'. A two-way one's step parameter is written after 'yields', 'yields fn(x: T) Y'.");
        if (lexIsToken(FnToken))
            parseGenStepParm(parse, &gensig);
        gensig.ytype = lex->tokp;
        INode *ytype = parseType(parse);
        gensig.ytypeend = lex->prevend;
        if (ytype == unknownType)
            errorMsgLex(ErrorInvType, "Expected the type a generator yields after 'yields', as in 'fn () yields i64'.");
        else
            isgen = 1;
        if (isgen && lexIsToken(IdentToken) && lex->val.ident == endsName) {
            lexNextToken();
            gensig.etype = lex->tokp;
            INode *etype = parseType(parse);
            gensig.etypeend = lex->prevend;
            if (etype == unknownType) {
                errorMsgLex(ErrorInvType, "Expected the type of the value a generator ends with after 'ends', as in 'fn () yields u8 ends u64'.");
                gensig.etype = NULL;
            }
        }
    }
    else {
        INode *rettype = parseType(parse);
        clo->sig->rettype = rettype;
        clo->sig->retwritten = rettype != unknownType;
    }
    parse->inrettype = svinrettype;

    // Its body is its own: a generator's seams and the code around do not reach into it,
    // and its 'await's are not its actor's
    GenCtx *svgenctx = parse->genctx;
    int svgenoperand = parse->genoperand;
    int svtrydepth = parse->trydepth;
    uint32_t svawaits = parse->dcltexts ? parse->dcltexts->awaits : 0;
    parse->genctx = isgen ? parseGenClosureBegin(parse, &gensig) : NULL;
    GenCtx *genctx = parse->genctx;
    parse->genoperand = 0;
    parse->trydepth = 0;
    clo->body = parseExprBlock(parse, 0);
    // A closure that writes its return type is judged as a function is. Without it the type is
    // read off the body (or the place it is given to), and the last line may go either way
    // (a generator's body ends as a named one's does, its last line used by nothing)
    parseTailCheck(clo->body, isgen ? TailUnused : clo->sig->retwritten ? TailUsed : TailFree);
    if (isgen)
        clo->gen = parseGenClosureFinish(parse, clo, &gensig, genctx, (BlockNode*)clo->body, isasync);
    if (parse->dcltexts)
        parse->dcltexts->awaits = svawaits;
    parse->genctx = svgenctx;
    parse->genoperand = svgenoperand;
    parse->trydepth = svtrydepth;
    return (INode*)clo;
}

// 'try { ... }', with the lexer on 'try': a block whose '?' leaves the block with
// the failure, not the function, and whose value is that failure or the block's
// own last value wrapped (propagate.h). It is the block, marked FlagTry, its
// 'breaks' ready for the '?' inside, which type check aims at it. Its last line is
// read off the body, as a closure's return is: a value without ';', none with one
// (parseTailCheckBlock).
static INode *parseTry(ParseState *parse) {
    INode *at = (INode*)newNilLitNode();    // positioned on 'try'
    lexNextToken();
    ++parse->trydepth;
    BlockNode *blk = (BlockNode*)parseExprBlock(parse, 0);
    --parse->trydepth;
    inodeLexCopy((INode*)blk, at);
    blk->flags |= FlagTry;
    blk->breaks = newNodes(2);
    return (INode*)blk;
}

// Parse a term: literal, identifier, etc.
INode *parseTerm(ParseState *parse) {
    // A '(' that begins an entry after '<-' holds a list of entries; the word
    // is for this term alone
    int entryparen = parse->entryparen;
    parse->entryparen = 0;
    switch (lex->toktype) {
    case nilToken:
    {
        NilLitNode *node = newNilLitNode();
        lexNextToken();
        return (INode *)node;
    }
    case nullToken:
    {
        NullLitNode *node = newNullLitNode();
        lexNextToken();
        return (INode *)node;
    }
    // 'selfactor': in an actor's method, the actor's own handle
    case SelfActorToken:
    {
        SelfActorNode *node = newSelfActorNode();
        if (parse->dcltexts)
            ++parse->dcltexts->selfactors;
        lexNextToken();
        return (INode *)node;
    }
    case trueToken:
    {
        ULitNode *node = newULitNode(1, (INode*)boolType);
        lexNextToken();
        return (INode *)node;
    }
    case falseToken:
    {
        ULitNode *node = newULitNode(0, (INode*)boolType);
        lexNextToken();
        return (INode *)node;
    }
    case VoidToken:
    {
        VoidTypeNode *voidnode = newVoidNode();
        lexNextToken();
        return (INode *)voidnode;
    }
    case IntLitToken:
        {
            ULitNode *node = newULitNode(lex->val.uintlit, lex->langtype);
            // A character literal is the one integer literal the lexer types as char
            if (lex->langtype == (INode*)charType)
                node->flags |= FlagCharLit;
            lexNextToken();
            return (INode *)node;
        }
    case FloatLitToken:
        {
            FLitNode *node = newFLitNode(lex->val.floatlit, lex->langtype);
            lexNextToken();
            return (INode *)node;
        }
    case StringLitToken:
        {
            SLitNode *node = newSLitNode(lex->val.strlit, lex->strlen);
            lexNextToken();
            return (INode *)node;
        }
    case InterpToken:
        return parseInterpString(parse);
    case IdentToken:
    {
        INode *name = (INode*)parseNameUse(parse);
        // 'x => x * 2': a closure of one parameter
        if (lexIsToken(FatArrowToken) && !parse->intype) {
            Nodes *names = newNodes(1);
            nodesAdd(&names, name);
            return parseClosureArrow(parse, names, name);
        }
        return name;
    }
    // A closure in the full form, a value: 'fn (u: f32) [ribs] f32 { ... }'
    case FnToken:
        // Where a type is written, 'fn(i32) i32' is a signature: the callable
        // type of 'Uni[fn(i32) i32]' and of a type argument
        if (parse->intype)
            return parseFnBound(parse);
        return parseClosureFn(parse, 0);
    case LParenToken:
        {
            INode *node;
            lexNextToken();
            // '() => 5': a closure of no parameters
            if (lexIsToken(RParenToken) && !entryparen) {
                INode *at = (INode*)newNilLitNode();
                lexNextToken();
                if (lexIsToken(FatArrowToken))
                    return parseClosureArrow(parse, NULL, at);
                errorMsgNode(at, ErrorBadTerm, "Invalid term: expected name, literal, etc.");
                return NULL;
            }
            int svinlist = parse->inlist;
            parse->inlist = 1;
            node = entryparen ? parseEntries(parse) : parseAnyExpr(parse);
            // '(a ..< b)' and '(a ..= b)': a number range in parentheses, which
            // 'parallel()' is asked of. A range is no value otherwise, which name
            // resolution says of one that nothing asks (pareach.c)
            if (!entryparen && !parse->intype && node && lexIsRangeOp()) {
                if (lexIsToken(EllipsisToken))
                    parseRangeEllipsis();
                else if (lexIsToken(DotDotToken))
                    parseRangeBare();
                FnCallNode *range = newFnCallOp(node, lexIsToken(DotDotLessToken) ? "..<" : "..=", 1);
                inodeLexCopy((INode*)range, node);
                inodeLexCopy(range->methfld, node);
                lexNextToken();
                INode *rangeend = parseSimpleExpr(parse);
                if (rangeend != NULL) {
                    nodesAdd(&range->args, rangeend);
                    node = (INode*)range;
                }
            }
            parse->inlist = svinlist;
            parseCloseTok(RParenToken);
            // '(a, b) => a < b': a closure of these parameters
            if (lexIsToken(FatArrowToken) && node && !parse->intype) {
                Nodes *names = node->tag == TupleTag ? ((TupleNode*)node)->elems : NULL;
                if (names == NULL) {
                    names = newNodes(1);
                    nodesAdd(&names, node);
                }
                return parseClosureArrow(parse, names, node);
            }
            return node;
        }
    case LBracketToken:
        return parseArrayLit(parse);
    case NewToken:
    case TrynewToken:
        return parseNew(parse);
    // An 'if', a 'match', a loop or a block met as a term is an operand of an
    // expression, which a generator's 'yield' may not stand in: a value made
    // before it would have to be kept across the seam (parsegen.c)
    case IfToken:
    case MatchToken:
    case WhileToken:
    case EachToken:
    case LifetimeToken:
    case LCurlyToken:
    case TryToken:
    case HashIfToken:
    {
        INode *node;
        ++parse->genoperand;
        switch (lex->toktype) {
        case HashIfToken: node = parseHashIfExpr(parse); break;
        case TryToken: node = parseTry(parse); break;
        case IfToken: node = parseIf(parse); break;
        case MatchToken: node = parseMatch(parse); break;
        case WhileToken: node = parseWhile(parse, NULL, 0); break;
        case EachToken: node = parseEach(parse, NULL, 0); break;
        case LifetimeToken: node = parseLifetime(parse, 0); break;
        default: node = parseExprBlock(parse, 0); break;
        }
        --parse->genoperand;
        // An operand's value is used
        parseTailCheck(node, TailUsed);
        return node;
    }
    // 'async fn () .. yields T' is an async generator's closure. Else 'async fn'
    // declares an actor's behaviour, in an actor's body: reported, as 'async'
    // alone is, and the declaration passed over
    case AsyncToken:
        if (parseAsyncGenAhead() && !parse->intype) {
            lexNextToken();   // past 'async'
            return parseClosureFn(parse, 1);
        }
        parseBehaviourWords("a function's body");
        return NULL;
    case HashSizeToken:
    case HashAlignToken:
        return parseMetaLayout(parse);
    // A fact of the build is read in a '#if' condition; a '#elif' or '#else' continues a '#if'
    case HashOsToken:
    case HashArchToken:
    case HashDebugToken:
    case HashDefinedToken:
    case HashDefineToken:
        parseMetaFactStray();
        return NULL;
    case HashElifToken:
    case HashElseToken:
    case HashEachToken:
        parseMetaStray(parse);
        return NULL;
    // A meta variable stands for what the layer holds of it: a loop's item or a number
    case MetaVarToken:
        return parseMetaTerm(parse);
    // 'yield' gives no value back, in a two-way generator either: each input
    // is read in the step's parameter
    case YieldToken:
        if (parse->genctx && parse->genctx->stepname) {
            errorMsgLex(ErrorYieldPlace,
                "'yield' is a statement and gives no value back: in a two-way generator the next input is read in the step's parameter, '%s', after the 'yield'.",
                &parse->genctx->stepname->namestr);
            lexNextToken();
            // The value written after it is read and dropped, so the statement ends where it does
            if (!parseIsEndOfStatement())
                return parseAnyExpr(parse);
            return NULL;
        }
        // fall through: anywhere else it is no term
    default:
        errorMsgLex(ErrorBadTerm, "Invalid term: expected name, literal, etc.");
        if (!lexIsToken(SemiToken))
            lexNextToken(); // Avoid infinite loop
        return NULL;
    }
}

// The value of a named argument, as parseArg reads it
INode *parseArgValue(ParseState *parse) {
    return parseContentsAfter(parse, parseSimpleExpr(parse));
}

// Parse a function/method call argument
INode *parseArg(ParseState *parse) {
    INode *arg = parseContentsAfter(parse, parseSimpleExpr(parse));
    if (lexIsToken(ColonToken)) {
        // The name failed to parse (a keyword, say: parseTerm reported it and
        // returned NULL). Read the value after the ':' so the argument list
        // stays in step, and give no node.
        if (arg == NULL) {
            lexNextToken();
            parseContentsAfter(parse, parseSimpleExpr(parse));
            return NULL;
        }
        if (arg->tag != NameUseTag)
            errorMsgNode((INode*)arg, ErrorNoName, "Expected a named identifier");
        arg = (INode*)newNamedValNode(arg);
        lexNextToken();
        ((NamedValNode *)arg)->val = parseContentsAfter(parse, parseSimpleExpr(parse));
    }
    return arg;
}

// Parse multiple arguments inside () or []. Return a Nodes containing all argument nodes.
Nodes *parseArgs(ParseState *parse) {
    int closetok = lex->toktype == LBracketToken ? RBracketToken : RParenToken;
    lexNextToken();
    Nodes *args = newNodes(8);
    int svinlist = parse->inlist;
    parse->inlist = 1;
    // A '#each' among a call's arguments (not an index's) makes named arguments, one for each field
    // of a type parameter; the call's clone expands it (cloneFieldEachArgs)
    int paren = closetok == RParenToken;
    if (!lexIsToken(closetok)) {
        while (1) {
            if (paren && lexIsToken(HashEachToken)) {
                INode *loop = parseHashEachArg(parse);
                if (loop)
                    nodesAdd(&args, loop);
            }
            else
                nodesAdd(&args, parseArg(parse));
            if (!lexIsToken(CommaToken))
                break;
            lexNextToken();
        }
    }
    parse->inlist = svinlist;
    parseCloseTok(closetok);
    return args;
}

// One argument inside '[...]'. A static permission is a keyword, so it is no
// term, and is taken here as the permission it names: 'Rc[mut, Node]' is a
// managed reference type, its permission first (fnCallLowerManagedRef). What a
// permission may be an argument of is type check's to judge.
static INode *parseIndexArg(ParseState *parse) {
    if (lexIsToken(PermToken)) {
        INode *perm = newPermUseNode((PermNode*)lex->val.ident->node);
        lexNextToken();
        return perm;
    }
    // A lifetime: 'Cursor['a]'. Held as a name use of its name, which begins
    // with the quote no other name can, until parseIndexArgs takes it out.
    if (lexIsToken(LifetimeToken)) {
        INode *life = (INode*)newNameUseNode(lex->val.ident);
        lexNextToken();
        return life;
    }
    // A signature, 'Uni[fn(i32) i32]' or 'apply[fn(i32) i32](...)': a type
    // argument. Nothing indexes by a closure.
    if (lexIsToken(FnToken)) {
        INode *sig = parseFnBound(parse);
        // 'Uni[fn(i32) i32 + Sendable]': markers of the value, joined as any type
        // joined to another, by '+' (a sum node type check reads, fnCallMarkSplit)
        while (lexIsToken(PlusToken)) {
            FnCallNode *sum = newFnCallOpname(sig, plusName, 2);
            lexNextToken();
            if (lexIsToken(IdentToken))
                nodesAdd(&sum->args, (INode*)parseNameUse(parse));
            else {
                errorMsgLex(ErrorMarkUse, "After a '+' in a type go the markers of the value, '+ Sendable', '+ Shareable' and '+ ShapeKeeping'.");
                return sig;
            }
            sig = (INode*)sum;
        }
        return sig;
    }
    // 'Iterable[i64, Cursor = u8]' in a type: an associated type fixed in a
    // constraint, an equality constraint, which is not built. Refused at the '=',
    // and what follows read as the type it would be
    if (parse->intype && lexIsToken(IdentToken)) {
        char *p = lex->srcp;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
            ++p;
        if (*p == '=' && p[1] != '=') {
            Name *assoc = lex->val.ident;
            lexNextToken();
            errorMsgLex(ErrorAssocEquality,
                "An associated type is said by the type that meets the trait, not fixed in a constraint: '%s = ...' here is an equality constraint (Rust's 'Item = u8'), which is not built.",
                &assoc->namestr);
            lexNextToken();
            parseType(parse);
            return NULL;
        }
    }
    return parseArg(parse);
}

// Is this an argument parseIndexArg read as a lifetime? An argument that failed
// to parse is NULL (parseTerm's reported error), and is none.
static int parseIsLifeArg(INode *arg) {
    return arg != NULL && arg->tag == NameUseTag && ((NameUseNode*)arg)->namesym->namestr == '\'';
}

// A lifetime is named only in a type of a function's signature, or of a
// struct's field, where it is checked (lifetime.h): answer whether it may be
// here, refusing it if not. A field's names are noted for its struct to
// declare or check (lifeStructDeclare). 'at' is where the name is written,
// or NULL while the lexer is on it.
static int parseLifeNamed(ParseState *parse, Name *name, INode *at) {
    if (parse->intype && parse->lifesig) {
        parse->lifesig->lifenamed = 1;
        return 1;
    }
    if (parse->intype && parse->lifestruct) {
        if (name != staticLifeName) {
            if (parse->lifestruct->lifeparms == NULL)
                parse->lifestruct->lifeparms = newLifeParms();
            LifeParms *parms = parse->lifestruct->lifeparms;
            if (parms->usedat == NULL)
                parms->usedat = newNodes(4);
            nodesAdd(&parms->usedat, at ? at : (INode*)newNameUseNode(name));
        }
        return 1;
    }
    // An invariant lifetime may be named in a type inside a body too -- a
    // cast making a key from a pointer, a variable's type, a generic's type
    // argument ('None[&'=a Node['=a]]', which the parser cannot yet tell from
    // a value) -- since what it stands for is checked as an identity wherever
    // a value meets a type (lifeBrandsCoerce): it must be one the function's
    // signature names (lifeBrandKnown)
    if (lifeIsInvariant(name))
        return 1;
    char *msg = parse->intype
        ? "A lifetime is named in the types of a function's signature and of a struct's fields, not in a variable's type."
        : "A lifetime is named on a borrowed reference type ('&'a T') or on a type's use ('Cursor['a]'), not on a borrow or a value.";
    if (at)
        errorMsgNode(at, ErrorLifetimePlace, "%s", msg);
    else
        errorMsgLex(ErrorLifetimePlace, "%s", msg);
    return 0;
}

// '...' is no range operator. Said at the token, with the two that are; the
// caller goes on reading it as '..=', so the rest of the range is checked too.
void parseRangeEllipsis(void) {
    errorMsgLex(ErrorRangeEllipsis, "'...' is not a range operator. 'a ..= b' runs through b, and 'a ..< b' stops before b.");
}

// A bare '..' before an end does not say whether the end is included, so it is
// refused at the token. The caller goes on reading it as
// '..=', which is what '..' once meant, so the rest of the range is checked too.
void parseRangeBare(void) {
    errorMsgLex(ErrorRangeBare, "'..' does not say whether the range includes its end: write '..<' to stop before the end, or '..=' to include it.");
}

// Where a token began, kept to report it after the lexer has moved on
typedef struct LexSpot {
    char *tokp;
    char *linep;
    uint32_t linenbr;
} LexSpot;

static void parseRangeBareAt(LexSpot spot) {
    LexSpot now = {lex->tokp, lex->linep, lex->linenbr};
    lex->tokp = spot.tokp;
    lex->linep = spot.linep;
    lex->linenbr = spot.linenbr;
    parseRangeBare();
    lex->tokp = now.tokp;
    lex->linep = now.linep;
    lex->linenbr = now.linenbr;
}

// The name a '[...]' suffix of 'node' would name lifetimes on: 'node' itself
// when it is a name alone, and the last name of a path, 'ir.Compile' or
// 'stack[i64].Cursor', which name resolution collapses to that name with its
// lifetimes (and refuses where the path goes through a value). NULL for any
// other node.
static NameUseNode *parseLifeHolder(INode *node) {
    if (node == NULL)
        return NULL;
    if (node->tag == NameUseTag)
        return (NameUseNode*)node;
    if (node->tag != FnCallTag)
        return NULL;
    FnCallNode *path = (FnCallNode*)node;
    if (path->methfld == NULL || path->methfld->tag != NameUseTag || path->args != NULL
        || (path->flags & (FlagIndex | FlagOperator)))
        return NULL;
    INode *base = path->objfn;
    // 'stack[i64].Cursor': a generic module's instance stands before the name
    if (base && base->tag == FnCallTag && (base->flags & FlagIndex) && ((FnCallNode*)base)->methfld == NULL)
        base = ((FnCallNode*)base)->objfn;
    return parseLifeHolder(base) ? (NameUseNode*)path->methfld : NULL;
}

// Parse the arguments of an index, 'x[...]': a list of expressions, or one range
// that a borrow makes a slice of part of an array (doc/manual/
// lib-collections.html#subslices, "Subslices"). 'a..=b' includes b and 'a..<b' stops before it; a
// missing start is 0, and a missing end, 'a..', is the array's end. A bare '..'
// before an end is refused (parseRangeBare). A range is
// held on the index as FlagRange, its arguments the start and, unless it runs
// to the end, the end; FlagRangeIncl says the end was written with '..=' (or '..').
//
// The lifetimes a type's use names, 'Cursor['a]', 'Parser['s, 'r]', or
// 'Cursor['a, T]' beside its type arguments, are taken out of the arguments
// into the name's LifeUse (lifetime.h), in the order written: a lifetime is
// never instanced, so it is no argument of the instance. Where a lifetime may
// not be named (parseLifeNamed), or on a type not named alone, it is refused.
static Nodes *parseIndexArgsIn(ParseState *parse, FnCallNode *fncall);
static Nodes *parseIndexArgs(ParseState *parse, FnCallNode *fncall) {
    int svinlist = parse->inlist;
    parse->inlist = 1;
    Nodes *args = parseIndexArgsIn(parse, fncall);
    parse->inlist = svinlist;
    uint32_t nlifes = 0;
    INode **nodesp;
    uint32_t cnt;
    for (nodesFor(args, cnt, nodesp)) {
        if (parseIsLifeArg(*nodesp))
            ++nlifes;
    }
    if (nlifes == 0)
        return args;
    Nodes *types = newNodes(args->used - nlifes + 1);
    LifeUse *lifeuse = memAllocBlk(sizeof(LifeUse));
    lifeuse->names = memAllocBlk(nlifes * sizeof(Name *));
    lifeuse->count = 0;
    lifeuse->typeargs = NULL;
    lifeuse->at = NULL;
    lifeuse->held = NULL;
    int allowed = 1;
    for (nodesFor(args, cnt, nodesp)) {
        if (!parseIsLifeArg(*nodesp)) {
            nodesAdd(&types, *nodesp);
            continue;
        }
        Name *name = ((NameUseNode*)*nodesp)->namesym;
        if (lifeuse->at == NULL)
            lifeuse->at = *nodesp;
        if (allowed && !parseLifeNamed(parse, name, *nodesp))
            allowed = 0;
        lifeuse->names[lifeuse->count++] = name;
    }
    if (allowed) {
        NameUseNode *holder = parseLifeHolder(fncall->objfn);
        if (holder)
            holder->lifeuse = lifeuse;
        else
            errorMsgNode(lifeuse->at, ErrorLifetimeArgs, "Lifetimes are named on a struct's use by its name: 'Cursor['a]'.");
    }
    return types;
}

static Nodes *parseIndexArgsIn(ParseState *parse, FnCallNode *fncall) {
    lexNextToken();
    Nodes *args = newNodes(2);
    INode *start = NULL;
    if (!lexIsRangeOp()) {
        if (lexIsToken(RBracketToken)) {
            lexNextToken();
            return args;
        }
        start = parseIndexArg(parse);
        if (!lexIsRangeOp()) {
            nodesAdd(&args, start);
            while (lexIsToken(CommaToken)) {
                lexNextToken();
                nodesAdd(&args, parseIndexArg(parse));
            }
            parseCloseTok(RBracketToken);
            return args;
        }
    }

    // A range. '..=' runs through its end and '..<' stops before it; a range
    // with no end runs to the array's end, which '..=' and '..<' would both reach.
    // A '..' followed by an end is refused, with a start or without; with no end,
    // 'a..' runs to the end and '..' is the whole
    fncall->flags |= FlagRange;
    int stopsbefore = lexIsToken(DotDotLessToken);
    int includes = lexIsToken(DotDotEqToken);
    if (lexIsToken(EllipsisToken))
        parseRangeEllipsis();
    int bare = lexIsToken(DotDotToken);
    LexSpot dots = {lex->tokp, lex->linep, lex->linenbr};
    lexNextToken();
    if (start == NULL)
        start = (INode*)newULitNode(0, (INode*)usizeType);
    nodesAdd(&args, start);
    if (!lexIsToken(RBracketToken)) {
        if (bare)
            parseRangeBareAt(dots);
        nodesAdd(&args, parseSimpleExpr(parse));
        if (!stopsbefore)
            fncall->flags |= FlagRangeIncl;
    }
    else if (stopsbefore)
        errorMsgLex(ErrorBadIndex, "A range that stops before its end, '..<', must say where it ends; 'a..' runs to the end");
    else if (includes)
        errorMsgLex(ErrorBadIndex, "A range that includes its end, '..=', must say where it ends; 'a..' runs to the end");
    parseCloseTok(RBracketToken);
    return args;
}

// Skip what a field list holds that is no name, to the ')' that closes the list
// (or the end of the statement), the parentheses inside it paired off
static void parseFieldListSkip(void) {
    int depth = 0;
    while (!lexIsToken(SemiToken) && !lexIsToken(RCurlyToken) && !lexIsToken(EofToken)) {
        if (lexIsToken(LParenToken))
            ++depth;
        else if (lexIsToken(RParenToken) && depth-- == 0)
            return;
        lexNextToken();
    }
}

// Parse the field list of 'x.(a, b)', the '(' being the token the lexer is at:
// field names, or for a tuple the numbers of its elements. Type check says which
// the value's type wants, and whether the names fit it.
static INode *parseFieldList(ParseState *parse, INode *obj) {
    DestructNode *list = newDestructNode(obj);
    lexNextToken();
    if (lexIsToken(RParenToken))
        errorMsgLex(ErrorFldListForm, "A field list names the fields it takes, `x.(a, b)`; this one names none.");
    else while (1) {
        // Only names and numbers go in a list, one then a comma or the end
        if (lexIsToken(IdentToken))
            nodesAdd(&list->names, (INode*)newMemberUseNode(lex->val.ident));
        else if (lexIsToken(IntLitToken))
            nodesAdd(&list->names, (INode*)newULitNode(lex->val.uintlit, lex->langtype));
        else {
            errorMsgLex(ErrorFldListForm, "Name a field, `x.(a, b)`, or number a tuple's element, `t.(0, 2)`; this is neither.");
            parseFieldListSkip();
            break;
        }
        lexNextToken();
        if (lexIsToken(CommaToken)) {
            lexNextToken();
            continue;
        }
        if (!lexIsToken(RParenToken)) {
            errorMsgLex(ErrorFldListForm, "Name a field, `x.(a, b)`, or number a tuple's element, `t.(0, 2)`; this is neither.");
            parseFieldListSkip();
        }
        break;
    }
    parseCloseTok(RParenToken);
    return (INode*)list;
}

// Parse a '.'-based method call/field access
INode *parseDotCall(ParseState *parse, INode *node, uint16_t flags) {
    FnCallNode *fncall = newFnCallNode(node, 0);
    fncall->flags |= flags;
    lexNextToken();

    // 'x.(a, b)': the named fields of x
    if (lexIsToken(LParenToken))
        return parseFieldList(parse, node);

    // '.[i]': the element of 'this', as 'this[i]' (a '[' suffix of the node
    // returned, which the caller goes on to read). Only 'this' has this
    // short form
    if (lexIsToken(LBracketToken) && node->tag == NameUseTag
        && ((NameUseNode*)node)->namesym == thisName)
        return node;

    // Get field/method name. 'await' is a keyword, but no expression follows a
    // '.', so it may name the convention method a type is awaited by (ir/exp/await.c)
    if (lexIsToken(IdentToken) || lexIsToken(AwaitToken))
        fncall->methfld = (INode*)newMemberUseNode(lex->val.ident);
    // Or the splice of a '#each #f in #fields(T)': 'x.#f' is x's field that pass describes
    else if (lexIsToken(MetaVarToken) && parseMetaIsFieldVar(lex->val.ident))
        fncall->methfld = (INode*)newMemberUseNode(lex->val.ident);
    // Or integer constant (for tuple element)
    else if (lexIsToken(IntLitToken)) {
        fncall->methfld = (INode*)newULitNode(lex->val.uintlit, lex->langtype);
    }
    else
        errorMsgLex(ErrorNoMbr, "This should be a named field/method");
    lexNextToken();

    // Parentheses after '.' are part of same fncall operation
    if (lexIsToken(LParenToken))
        fncall->args = parseArgs(parse);
    return (INode*)fncall;
}

// A term that ends its suffixes in a value expression is, when it is a name alone
// ('Lamp.Red', 'None'), a member path ('Lamp.Red' before name resolution collapses
// it) or a name with type arguments in brackets ('None[i32]'), possibly the
// construction of an empty variant, which type check decides by what the name
// binds to (FlagValueTermName, FlagValueTermCall). Not marked where a type is
// written (parseType), nor where a pattern is (parseMatchPattern clears it).
static void parseMarkValueTerm(ParseState *parse, INode *node) {
    if (parse->intype || node == NULL)
        return;
    if (node->tag == NameUseTag)
        node->flags |= FlagValueTermName;
    else if (node->tag == FnCallTag) {
        FnCallNode *call = (FnCallNode*)node;
        if (call->args == NULL && call->methfld && (call->flags & FlagOperator) == 0)
            call->flags |= FlagValueTermCall;
        else if ((call->flags & FlagIndex) && call->methfld == NULL && call->args != NULL)
            call->flags |= FlagValueTermCall;
    }
}

// 'x?', with the lexer on the '?': what 'x' holds, or an early return of its
// failure (propagate.h). The block holds 'x' in a hidden variable, and type
// check, once it knows whether 'x' is a Result or an Option and what the
// function returns, builds the test and the return after it (propagateLower).
// The block is positioned on the '?', which every report about it names.
static INode *parsePropagate(ParseState *parse, INode *node) {
    BlockNode *blk = newBlockNode();
    blk->flags |= FlagPropagate;
    // A generator hands its caller items through 'yield', and its 'return' ends
    // the walk: it has no Result or Option of its own for a '?' to return. A
    // '?' in a 'try' block leaves the block instead
    if (parse->genctx && parse->trydepth == 0)
        errorMsgLex(ErrorQuesReturn,
            "'?' returns a failure from the function it is in, and a generator returns nothing but its items, through 'yield'. Use 'match' or let-else here.");
    VarDclNode *held = newVarDclFull(anonName, VarDclTag, unknownType, (INode*)immPerm, node);
    held->flags |= FlagQuesHeld;
    inodeLexCopy((INode*)held, node);
    nodesAdd(&blk->stmts, (INode*)held);
    lexNextToken();
    return (INode*)blk;
}

// This processes all suffix operators successively
// Returns a node with first suffix inner-most, last is outermost.
// 'awaited' stops them before a '?': the term is the operand of an 'await',
// which the '?' follows (parsePrefix).
static INode *parseSuffixUntil(ParseState *parse, INode *node, uint16_t flags, int awaited) {
    // A term that failed to parse has been reported (parseTerm) and is NULL:
    // no suffix has anything to apply to, so the ones after it go unread, as
    // the other readers of a failed term leave what follows it
    if (node == NULL)
        return NULL;

    // Process as many suffixes as we have, each applying to the term before
    while (1) {
        // '?': not where a type is read, whose '?' is an Option's sugar
        // written before the type, nor ahead of an 'await' still to apply
        if (lexIsToken(QuesToken) && !parse->intype && !awaited) {
            // What '?' takes is a value: 'None[i32]?' constructs the variant
            parseMarkValueTerm(parse, node);
            node = parsePropagate(parse, node);
            continue;
        }

        if (lexIsToken(DotToken)) {
            node = parseDotCall(parse, node, flags);
        }

        // Handle () suffix and enclosed arguments
        else if (lexIsToken(LParenToken)) {
            FnCallNode *fncall = newFnCallNode(node, 0);
            fncall->flags |= flags;
            fncall->args = parseArgs(parse);
            node = (INode*)fncall;
        }

        // Handle [] indexing suffix and enclosed arguments
        else if (lexIsToken(LBracketToken)) {
            FnCallNode *fncall = newFnCallNode(node, 0);
            fncall->flags |= flags | FlagIndex;
            fncall->args = parseIndexArgs(parse, fncall);
            // A struct's use naming only its lifetimes, 'Cursor['a]', is the
            // name or path itself, whose last name holds them
            NameUseNode *holder = parseLifeHolder(node);
            if (fncall->args->used == 0 && holder && holder->lifeuse)
                continue;
            node = (INode*)fncall;
        }

        // Handle postfix ++
        else if (lexIsToken(IncrToken)) {
            node = (INode*)newFnCallOpname(node, incrPostName, 0);
            node->flags |= FlagLvalOp;
            lexNextToken();
        }

        // Handle postfix --
        else if (lexIsToken(DecrToken)) {
            node = (INode*)newFnCallOpname(node, decrPostName, 0);
            node->flags |= FlagLvalOp;
            lexNextToken();
        }

        // No suffix, we are done with suffixes
        else {
            parseMarkValueTerm(parse, node);
            return node;
        }
    }
    return node; // we never get here
}

INode *parseSuffix(ParseState *parse, INode *node, uint16_t flags) {
    return parseSuffixUntil(parse, node, flags, 0);
}

// Parse a term wrapped by any suffixes.
// This is the normal precedence (except for borrowed references)
INode *parseSuffixTerm(ParseState *parse) {
    return parseSuffix(parse, parseTerm(parse), 0);
}

INode *parsePrefix(ParseState *parse);

// What may follow the type a reference type points at, in a type: a bound,
// '&<Trait + 'a': what the value a virtual reference points at holds lives at
// least as long as ''a' (lifetime.h, "Lifetime bounds"), named where a lifetime
// may be; and the markers of what it points at, '&<Trait + Shareable': the
// value behind a virtual reference has a hidden type, so the reference says what
// that type is promised to be (reference.h, RefNode.marks). Any order.
static void parseRefBounds(ParseState *parse, RefNode *anode) {
    while (parse->intype && lexIsToken(PlusToken)
        && (lexPeekIsLifetime() || (anode->tag == VirtRefTag && lexPeekIsIdent()))) {
        lexNextToken();
        if (lexIsToken(IdentToken)) {
            uint8_t mark = refMarkOfName(lex->val.ident);
            if (mark == 0)
                errorMsgLex(ErrorMarkUse, "After a '+' in a virtual reference's type go a lifetime bound, '+ 'a', or the markers of the value it points at, '+ Sendable', '+ Shareable' and '+ ShapeKeeping'; other traits are not intersected yet.");
            else
                anode->marks |= mark;
            lexNextToken();
            continue;
        }
        Name *bound = lex->val.ident;
        if (anode->tag != VirtRefTag)
            errorMsgLex(ErrorLifetimeBound, "A lifetime bound is said of a type whose insides are unknown: a virtual reference's, '&<Trait + 'a', or a type parameter's, '[T + 'a]'. A plain reference or slice names its own lifetime, '&'a T'.");
        else if (lifeIsInvariant(bound))
            errorMsgLex(ErrorLifetimeInvariant, "A bound says what the borrows inside a type outlive, and an invariant lifetime has no order to say it with.");
        else if (parseLifeNamed(parse, bound, NULL)) {
            anode->bound = bound;
            lifeVirtBoundSeen = 1;
            if (bound == staticLifeName)
                lifeStaticBoundSeen = 1;
        }
        lexNextToken();
    }
}

// Parse an "ampersand term" for a borrowed ref type or constructor:
// - Some reference type ('&', '&[]' or '&<')
// - Lifetime, in a type
// - Static permission
// - Borrowed ref term (including to an anonymous function or closure)
INode *parseAmper(ParseState *parse) {
    // Create appropriate RefNode, depending on ampersand operator
    RefNode *anode;
    switch (lex->toktype) {
    case AmperToken:
        anode = newRefNode(RefTag); break;
    case ArrayRefToken:
        anode = newRefNode(ArrayRefTag);
        anode->bracketSpelled = 1;
        break;
    case VirtRefToken:
        anode = newRefNode(VirtRefTag); break;
    }
    lexNextToken();

    // Lifetime (optional), before the permission, as the grammar and Rust
    // place it: '&'a mut T'. It is named only on a borrowed reference type in a
    // function's signature or a struct's field, where it is checked
    // (lifetime.h).
    if (lexIsToken(LifetimeToken)) {
        // A key is a plain reference: a slice or a virtual reference reaches
        // what it points at by indexing or dispatch, which no arena's '[]' does
        if (lifeIsInvariant(lex->val.ident) && anode->tag != RefTag)
            errorMsgLex(ErrorLifetimeInvariant, "An invariant lifetime is on a plain reference, '&'=a T': a slice or a virtual reference does not take one.");
        else if (parseLifeNamed(parse, lex->val.ident, NULL))
            anode->lifename = lex->val.ident;
        lexNextToken();
    }

    // Static permission (optional). In a type, 'new' is the permission of an
    // initializer's 'self', '&new'; in a value, '&Point(1, 2)' is a borrow
    // of a construction.
    if (lexIsToken(NewToken) && parse->intype) {
        anode->perm = newPermUseNode(newPerm);
        lexNextToken();
    }
    else
        anode->perm = parsePerm();

    // Handle borrowed reference to anonymous function/closure
    // Note: This could also be a ref to a function signature. We sort this out later.
    if (lexIsToken(FnToken)) {
        // In a return type, '&fn' is a function-signature type and nothing
        // more: a '{' after the signature opens the body of the function whose
        // return type this is. The signature is read here rather than by
        // parseFn, which would take that block as an anonymous function's own.
        if (parse->inrettype) {
            lexNextToken();
            // '&fn @c (...)': the type of a reference to a C-named function
            int ccall = lexIsToken(CAttrToken);
            if (ccall)
                lexNextToken();
            if (lexIsToken(IdentToken)) {
                errorMsgLex(WarnName, "Unnecessary function name is ignored");
                lexNextToken();
            }
            anode->vtexp = parseFnSig(parse, 1);
            ((FnSigNode*)anode->vtexp)->ccall = (uint8_t)ccall;
            parseFnSigSettle(parse, (FnSigNode*)anode->vtexp, 1);
            parseRefBounds(parse, anode);
            return (INode *)anode;
        }
        FnDclNode *fndcl = (FnDclNode*)parseFn(parse, ParseMayAnon | ParseMayImpl | ParseMaySig | ParseEmbedded);
        if (fndcl->value) {
            // If we have an implemented function, we need to move it to the module so it gets generated
            // Then refer to it using a nameuse node as part of this reference node
            // and remember what the function around it declares, so a name it cannot see
            // can say the literal is a function reference (nameUseNameRes)
            if (parse->loccnt) {
                fndcl->encnames = (Name**)memAllocBlk(parse->loccnt * sizeof(Name*));
                memcpy(fndcl->encnames, parse->locnames, parse->loccnt * sizeof(Name*));
                fndcl->encnamecnt = parse->loccnt;
            }
            nodesAdd(&parse->mod->nodes, (INode*)fndcl);
            dclInfoJoin((INode*)fndcl, (INode*)parse->mod);
            NameUseNode *fnname = newNameUseNode(anonName);
            // The name use is built after the whole function was parsed, so
            // it would otherwise point at the token after the body. Anything
            // reported on the use should point at the function it names.
            inodeLexCopy((INode*)fnname, (INode*)fndcl);
            fnname->dclnode = (INode*)fndcl;
            fnname->vtype = fndcl->vtype;
            anode->vtexp = (INode*)fnname;
        }
        else {
            // If no implementation, assume we have a function signature type instead
            anode->vtexp = fndcl->vtype;
            parseRefBounds(parse, anode);
        }
        return (INode *)anode;
    }

    // For a function parameter type, we allow incomplete reference types
    // where the type the reference points-to can be inferred later (typically, Self)
    if (lexIsToken(CommaToken) || lexIsToken(RParenToken)) {
        anode->vtexp = unknownType;
        return (INode *)anode;
    }

    // A borrow applies to the whole suffixed term, at the same precedence every
    // other prefix operator has: '&x.a' references the field and '&x[4]' the
    // fifth element, which is what doc/manual/mem-borrowing.html documents.
    //
    // This used to consume only the prefixed term and then re-apply the suffixes
    // to the borrow, so '&x.a' was '(&x).a' and reached codegen typed as the
    // field while returning the field's address. What made a borrow reach an
    // element -- '&[]' dispatch on a type that declares it -- is now borrow.c's
    // business, where the receiver's type is known.
    anode->vtexp = parsePrefix(parse);

    parseRefBounds(parse, anode);
    return (INode *)anode;
}

// Parse a "plus term", the retired spelling of a region-managed allocation,
// '+Rc-mut 5', and of a reference type, '+Rc-mut Node':
// - Some reference type ('+' or '+<')
// - Region and permission annotations
// An allocation is written 'Rc[i32](5)' or 'Rc[mut, Node](1)'
// (parseNew); one spelled with '+' is refused at type check (ErrorPlusAlloc),
// and '+<' at name resolution. A single or virtual reference TYPE is written
// 'Rc[mut, Node]', and type check refuses this spelling of one (plusSpelled); at a
// match pattern's root the parser does (castPatternMark), since a pattern names only the
// variant.
//
// There is no owning array reference: an owned run-time-sized array is a
// 'Uni[Array[T]]' (shared, 'Rc[Array[T]]'), a growable one a List. '+[]' stays a token so that it can be
// refused, once, at the token, and read through as the thin form so that what
// follows parses as written. A parse diagnostic ends the compile before name
// resolution, so what is built for it is never analysed.
INode *parsePlus(ParseState *parse) {
    // Create appropriate RefNode, depending on ampersand operator
    RefNode *anode;
    switch (lex->toktype) {
    case PlusToken:
        anode = newRefNode(RefTag); break;
    case PlusArrayRefToken:
        errorMsgLex(ErrorOwnedArrayRef,
            "There is no owning array reference '+[]': an owned run-time-sized array is a 'Uni[Array[T]]', shared as 'Rc[Array[T]]', and a growable one a List; a borrowed slice is '&Array[T]'.");
        anode = newRefNode(RefTag); break;
    case PlusVirtRefToken:
        anode = newRefNode(VirtRefTag); break;
    }
    anode->plusSpelled = 1;
    lexNextToken();

    // Region-managed reference starts with a region annotation
    if (!lexIsToken(IdentToken)) {
        errorMsgLex(ErrorBadTerm, "Expected region annotation.");
        return (INode *)anode;
    }
    anode->region = parseNameUse(parse);

    // Handle permission, if specified
    if (lexIsToken(DashToken)) {
        lexNextToken();
        if (lexIsToken(PermToken)) {
            anode->perm = newPermUseNode((PermNode*)lex->val.ident->node);
            lexNextToken();
        }
        else if (lexIsToken(IdentToken)) {
            anode->perm = parseNameUse(parse);
        }
        else {
            errorMsgLex(ErrorBadTerm, "Expected permission annotation.");
            return (INode *)anode;
        }
    }
    else
        anode->perm = newPermUseNode(uniPerm);

    // Handle type or value expression
    anode->vtexp = parsePrefix(parse);
    return (INode *)anode;
}

// 'trust' reaches one operand with its 'as' chain, which parseCast reads
INode *parseCast(ParseState *parse);

// Parse a prefix operator, then a term with its suffixes.
INode *parsePrefix(ParseState *parse) {
    // Only a '(' first opens an entry list (parseEntry): one after a prefix
    // operator is that operand's
    int entryparen = parse->entryparen;
    parse->entryparen = 0;
    // The operand of an 'await' is this term alone: a prefix operator here
    // takes the '?' after its own operand ('await -x?' awaits '-(x?)')
    int awaited = parse->awaitoperand;
    parse->awaitoperand = 0;
    switch (lex->toktype) {

    // 'trust' before an expression takes one operand with its suffixes and 'as'
    // chain (parseCast), not binary operators: 'trust *p = v' covers the write
    // and not 'v'. A block is such an operand, so 'trust { ... }' is the block
    case TrustToken:
    {
        char *trustkw = lex->tokp;
        lexNextToken();
        parse->entryparen = entryparen;
        parse->awaitoperand = awaited;
        INode *node = parseCast(parse);
        trustAddRange(trustkw, lex->prevend);
        return node;
    }

    // '.' sugar for: this.suffixes
    case DotToken:
    {
        INode *node = parseDotCall(parse, (INode*)newNameUseNode(thisName), 0);
        return parseSuffixUntil(parse, node, 0, awaited);
    }

    // '*' (dereference or pointer type)
    case StarToken:
    {
        StarNode *node = newStarNode(StarTag);
        lexNextToken();
        node->vtexp = parsePrefix(parse);
        return (INode *)node;
    }

    // '&', '&[]', '&<' (borrow ref type/constructor)
    case AmperToken:
    case ArrayRefToken:
    case VirtRefToken:
        return parseAmper(parse);

    // '+', '+<' (a pattern's root, or an allocation to be refused), and '+[]'
    // to be refused
    case PlusToken:
    case PlusArrayRefToken:
    case PlusVirtRefToken:
        return parsePlus(parse);

    // '?' (Option type)
    case QuesToken:
    {
        // Lower into 'Option[expr]'
        NameUseNode *option = newNameUseNode(optionName);
        FnCallNode *opttype = newFnCallNode((INode*)option, 1);
        opttype->tag = QuesTag;  // In name resolution pass, we will lower to FnCallTag or AllocTag
        lexNextToken();
        nodesAdd(&opttype->args, parsePrefix(parse));
        return (INode*)opttype;
    }

    // '-' (negative). Optimize for literals. A folded integer literal records
    // that it was negated, because its two's complement value alone cannot tell
    // '-1' from '18446744073709551615' when its range is checked
    case DashToken:
    {
        FnCallNode *node = newFnCallOpname(NULL, minusName, 0);
        lexNextToken();
        INode *argnode = parsePrefix(parse);
        // A char is no quantity, so a minus before one is left to be refused.
        // An operand parseTerm refused is NULL, already reported
        if (argnode && argnode->tag == ULitTag && !(argnode->flags & FlagCharLit)) {
            ((ULitNode*)argnode)->uintlit = 0 - ((ULitNode*)argnode)->uintlit;
            argnode->flags ^= FlagLitNeg;
            return argnode;
        }
        else if (argnode && argnode->tag == FLitTag) {
            ((FLitNode*)argnode)->floatlit = -((FLitNode*)argnode)->floatlit;
            return argnode;
        }
        node->objfn = argnode;
        return (INode *)node;
    }

    // '~' (bitwise not)
    case TildeToken:
    {
        FnCallNode *node = newFnCallOp(NULL, "~", 0);
        lexNextToken();
        node->objfn = parsePrefix(parse);
        return (INode *)node;
    }

    // '++' (prefix increment)
    case IncrToken:
    {
        FnCallNode *node = newFnCallOpname(NULL, incrName, 0);
        node->flags |= FlagLvalOp;
        lexNextToken();
        node->objfn = parsePrefix(parse);
        return (INode *)node;
    }

    // '--' (prefix decrement)
    case DecrToken:
    {
        FnCallNode *node = newFnCallOpname(NULL, decrName, 0);
        node->flags |= FlagLvalOp;
        lexNextToken();
        node->objfn = parsePrefix(parse);
        return (INode *)node;
    }

    // 'await' (a seam in an actor's method): what follows is what is awaited,
    // a prefix operand, so 'await f.get() + 1' adds to what the wait gives.
    // A '?' after the operand applies to what the wait gives, 'await x?' being
    // '(await x)?', and so do the suffixes after that '?' ('await x?[0]')
    case AwaitToken:
    {
        AwaitNode *node = newAwaitNode();
        if (parse->dcltexts)
            ++parse->dcltexts->awaits;
        lexNextToken();
        parse->awaitoperand = 1;
        node->exp = parsePrefix(parse);
        parse->awaitoperand = 0;
        if (lexIsToken(QuesToken))
            return parseSuffix(parse, (INode *)node, 0);
        return (INode *)node;
    }

    // No prefix operator: get the term with its suffixes
    default:
        parse->entryparen = entryparen;
        return parseSuffixUntil(parse, parseTerm(parse), 0, awaited);
    }
}

// 'into' is retired. A value converts with its type's method, 'u64.from(n)',
// and a reference narrows to a variant only where the variant the value holds
// is checked, by a 'match' or a bound 'if'. The word stays a keyword only to be
// refused; the type after it, if one is written, is read so that what follows
// parses, and the parse error keeps analysis from running.
static void parseRetiredInto(ParseState *parse) {
    errorMsgLex(ErrorInto,
        "'into' is retired: a value converts with its type's method, 'T.from(x)', and a reference narrows to a variant with a check, by a 'match' or 'if let &Variant(x) = &value'.");
    lexNextToken();
    parseType(parse);
}

// Parse type cast. Casts chain left to right: 'p as *T as usize' casts
// 'p as *T' to usize.
INode *parseCast(ParseState *parse) {
    INode *lhnode = parsePrefix(parse);
    while (1) {
        if (lexIsToken(IntoToken)) {
            parseRetiredInto(parse);
            continue;
        }
        if (!lexIsToken(AsToken))
            return lhnode;
        CastNode *node = newRecastNode(lhnode, unknownType);
        node->flags |= FlagWrittenAs;
        lexNextToken();
        node->typ = parseTypeReq(parse, "'as'");
        lhnode = (INode*)node;
    }
}

// Parse binary multiply, divide, rem operator
INode *parseMult(ParseState *parse) {
    INode *lhnode = parseCast(parse);
    while (1) {
        if (lexIsToken(StarToken)) {
            FnCallNode *node = newFnCallOpname(lhnode, multName, 2);
            lexNextToken();
            nodesAdd(&node->args, parseCast(parse));
            lhnode = (INode*)node;
        }
        else if (lexIsToken(SlashToken)) {
            FnCallNode *node = newFnCallOpname(lhnode, divName, 2);
            lexNextToken();
            nodesAdd(&node->args, parseCast(parse));
            lhnode = (INode*)node;
        }
        else if (lexIsToken(PercentToken)) {
            FnCallNode *node = newFnCallOpname(lhnode, remName, 2);
            lexNextToken();
            nodesAdd(&node->args, parseCast(parse));
            lhnode = (INode*)node;
        }
        else
            return lhnode;
    }
}

// Parse binary add, subtract operator
INode *parseAdd(ParseState *parse) {
    INode *lhnode = parseMult(parse);
    while (1) {
        if (lexIsToken(PlusToken)) {
            FnCallNode *node = newFnCallOpname(lhnode, plusName, 2);
            lexNextToken();
            nodesAdd(&node->args, parseMult(parse));
            lhnode = (INode*)node;
        }
        else if (lexIsToken(DashToken)) {
            FnCallNode *node = newFnCallOpname(lhnode, minusName, 2);
            lexNextToken();
            nodesAdd(&node->args, parseMult(parse));
            lhnode = (INode*)node;
        }
        else
            return lhnode;
    }
}

// Parse << and >> operators
INode *parseShift(ParseState *parse) {
    INode *lhnode;
    // Prefix '<<' or '>>' implies 'this'
    if (lexIsToken(ShlToken) || lexIsToken(ShrToken))
        lhnode = (INode *)newNameUseNode(thisName);
    else
        lhnode = parseAdd(parse);
    while (1) {
        if (lexIsToken(ShlToken)) {
            FnCallNode *node = newFnCallOpname(lhnode, shlName, 2);
            lexNextToken();
            nodesAdd(&node->args, parseAdd(parse));
            lhnode = (INode*)node;
        }
        else if (lexIsToken(ShrToken)) {
            FnCallNode *node = newFnCallOpname(lhnode, shrName, 2);
            lexNextToken();
            nodesAdd(&node->args, parseAdd(parse));
            lhnode = (INode*)node;
        }
        else
            return lhnode;
    }
}

// Parse bitwise And
INode *parseAnd(ParseState *parse) {
    INode *lhnode = parseShift(parse);
    while (1) {
        // '&&' after an operand is the logical and, not the bitwise and of a
        // borrow ('a & &b' is written with a space); parseAndLogicFrom reads it
        if (lexIsToken(AmperToken) && !lexIsAmpAmp()) {
            FnCallNode *node = newFnCallOpname(lhnode, andName, 2);
            lexNextToken();
            nodesAdd(&node->args, parseShift(parse));
            lhnode = (INode*)node;
        }
        else
            return lhnode;
    }
}

// Parse bitwise Xor
INode *parseXor(ParseState *parse) {
    INode *lhnode = parseAnd(parse);
    while (1) {
        if (lexIsToken(CaretToken)) {
            FnCallNode *node = newFnCallOpname(lhnode, xorName, 2);
            lexNextToken();
            nodesAdd(&node->args, parseAnd(parse));
            lhnode = (INode*)node;
        }
        else
            return lhnode;
    }
}

// Parse bitwise or
INode *parseOr(ParseState *parse) {
    INode *lhnode = parseXor(parse);
    while (1) {
        if (lexIsToken(BarToken)) {
            FnCallNode *node = newFnCallOpname(lhnode, orName, 2);
            lexNextToken();
            nodesAdd(&node->args, parseXor(parse));
            lhnode = (INode*)node;
        }
        else
            return lhnode;
    }
}

// The method a comparison token names, or NULL when the current token is not one
char *parseCmpOp() {
    switch (lex->toktype) {
    case EqToken:  return "==";
    case NeToken:  return "!=";
    case SameToken:    return "===";
    case NotSameToken: return "!==";
    case LtToken:  return "<";
    case LeToken:  return "<=";
    case ThreeWayToken: return "<=>";
    case GtToken:  return ">";
    case GeToken:  return ">=";
    default:       return NULL;
    }
}

// Parse comparison operator, following a left operand already parsed
static INode *parseCmpFrom(ParseState *parse, INode *lhnode) {
    char *cmpop = parseCmpOp();
    if (cmpop == NULL) {
        if (lexIsToken(IsToken)) {
            CastNode *node = newIsNode(lhnode, unknownType);
            lexNextToken();
            node->typ = parseTypeReq(parse, "'is'");
            castPatternMark(node->typ);
            return (INode*)node;
        }
        else
            return lhnode;
    }

    FnCallNode *node = newFnCallOp(lhnode, cmpop, 2);
    lexNextToken();
    nodesAdd(&node->args, parseOr(parse));
    return (INode*)node;
}

// Parse comparison operator
INode *parseCmp(ParseState *parse) {
    return parseCmpFrom(parse, parseOr(parse));
}

// Parse '!' logical operator
INode *parseNotLogic(ParseState *parse) {
    if (lexIsToken(NotToken)) {
        parse->entryparen = 0;
        LogicNode *node = newLogicNode(NotLogicTag);
        lexNextToken();
        node->lexp = parseNotLogic(parse);
        return (INode*)node;
    }
    return parseCmp(parse);
}

// Parse '&&' logical operator, following a left operand already parsed. The
// lexer keeps '&&' as two '&' tokens; after an operand they are the logical and.
static INode *parseAndLogicFrom(ParseState *parse, INode *lhnode) {
    while (lexIsAmpAmp()) {
        LogicNode *node = newLogicNode(AndLogicTag);
        lexNextToken();
        lexNextToken();
        node->lexp = lhnode;
        node->rexp = parseNotLogic(parse);
        lhnode = (INode*)node;
    }
    return lhnode;
}

// Parse '&&' logical operator
INode *parseAndLogic(ParseState *parse) {
    return parseAndLogicFrom(parse, parseNotLogic(parse));
}

// Parse '||' logical operator, following a left operand already parsed
static INode *parseOrExprFrom(ParseState *parse, INode *lhnode) {
    while (lexIsToken(OrOrToken)) {
        LogicNode *node = newLogicNode(OrLogicTag);
        lexNextToken();
        node->lexp = lhnode;
        node->rexp = parseAndLogic(parse);
        lhnode = (INode*)node;
    }
    return lhnode;
}

// Parse '||' logical operator
INode *parseOrExpr(ParseState *parse) {
    return parseOrExprFrom(parse, parseAndLogic(parse));
}

// This parses any kind of expression, including blocks, assignment or tuple
INode *parseSimpleExpr(ParseState *parse) {
    return parseOrExpr(parse);
}

// Finish parsing a simple expression whose first operand -- everything that
// binds tighter than a comparison, which parseOr parses -- is already in hand.
// A match's case reads that much before it can tell a range pattern, whose
// '..=' or '..<' follows it, from a condition.
INode *parseSimpleExprFrom(ParseState *parse, INode *lhnode) {
    return parseOrExprFrom(parse, parseAndLogicFrom(parse, parseCmpFrom(parse, lhnode)));
}

// Parse a comma-separated expression tuple
INode *parseTuple(ParseState *parse) {
    INode *exp = parseSimpleExpr(parse);
    if (lexIsToken(CommaToken)) {
        TupleNode *tuple = newTupleNode(4);
        nodesAdd(&tuple->elems, exp);
        while (lexIsToken(CommaToken)) {
            lexNextToken();
            nodesAdd(&tuple->elems, parseSimpleExpr(parse));
        }
        return (INode*)tuple;
    }
    else
        return exp;
}

// Parse an operator assignment
INode *parseOpEq(ParseState *parse, INode *lval, Name *opeqname) {
    FnCallNode *node = newFnCallOpname(lval, opeqname, 2);
    node->flags |= FlagOpAssgn | FlagLvalOp;
    lexNextToken();
    nodesAdd(&node->args, parseAnyExpr(parse));
    return (INode*)node;
}

// Is this a construction, which contents may follow after '<-': 'new a[Node](1)', or
// 'List[i32](100)', a type's name with parentheses? The parser cannot tell a type
// from a function, so any plain call is taken for one here, and name resolution
// has the callee's say (fnCallAppendNestNameRes): the entries of a call that is
// no construction are nested as a receiver's are that is none.
static int parseIsConstruction(INode *node) {
    if (node == NULL || node->tag != FnCallTag)
        return 0;
    FnCallNode *call = (FnCallNode*)node;
    if (call->flags & FlagNew)
        return 1;
    return call->methfld == NULL && call->args != NULL && !(call->flags & (FlagIndex | FlagOperator));
}

static INode *parseEntry(ParseState *parse);

// A value inside an entry: an expression, and a construction's contents after it
static INode *parseEntryValue(ParseState *parse) {
    return parseContentsAfter(parse, parseSimpleExpr(parse));
}

// Parse one entry on the right of '<-'. Besides a value, three forms are read
// here and nowhere else, each named by a contextual word or by ':' after its
// first expression:
// - 'n of x', n values, x evaluated for each: 'of' after an expression, where
//   no name could otherwise follow one;
// - 'fill x', x until the collection is full: 'fill' first, followed by a
//   value (lexNextOpensValue), so 'xs <- fill;' still appends a variable 'fill';
// - 'k: v', a key and its value.
// An entry that begins with '(' is a parenthesized list of entries
// (parseTerm), which is how a construction's contents are written inside
// another comma list: 'draw(List[i32]() <- (1, 2), x)'.
static INode *parseEntry(ParseState *parse) {
    // A whole entry that is an interpolated string, where the list is one entry
    // (after a construction in an argument list): its pieces, parenthesized
    if (parseInterpIsEntry()) {
        INode *entry = parseInterpEntry(parseInterpPieces(parse));
        lexNextToken();
        return entry;
    }
    if (lexIsToken(EachToken))
        return parseEachEntry(parse);
    // 'parallel' is a word only directly before 'each' (as parseExprBlock reads it)
    if (lexIsToken(IdentToken) && lex->val.ident == parallelName && lexNextIsWord("each")) {
        lexNextToken();
        return parseParallelEachEntry(parse);
    }
    if (lexIsToken(IdentToken) && lex->val.ident == fillName && lexNextOpensValue()) {
        EntryNode *fill = newEntryNode(FillEntryTag, NULL);
        lexNextToken();
        fill->val = parseEntryValue(parse);
        return (INode*)fill;
    }
    parse->entryparen = 1;
    INode *first = parseSimpleExpr(parse);
    parse->entryparen = 0;
    first = parseContentsAfter(parse, first);
    uint16_t tag;
    if (lexIsToken(IdentToken) && lex->val.ident == ofName)
        tag = OfEntryTag;
    else if (lexIsToken(ColonToken))
        tag = PairEntryTag;
    else
        return first;
    // The first expression was refused (parseTerm reported it and gave NULL).
    // Read the value after 'of' or ':' so the list stays in step, and give no node.
    if (first == NULL) {
        lexNextToken();
        parseEntryValue(parse);
        return NULL;
    }
    EntryNode *entry = newEntryNode(tag, first);
    inodeLexCopy((INode*)entry, first);
    lexNextToken();
    entry->val = parseEntryValue(parse);
    return (INode*)entry;
}

// Parse the entries on the right of '<-', separated by commas: one entry, or
// a tuple of them, which type check takes apart into one application each
// (contentsLower). The list runs to whatever ends it, the statement's ';'
// or a ')', across lines.
static INode *parseEntries(ParseState *parse) {
    // An interpolated string that is a whole entry stands for its pieces
    Nodes *pieces = NULL;
    INode *entry;
    if (parseInterpIsEntry()) {
        pieces = parseInterpPieces(parse);
        entry = parseInterpEntry(pieces);
        lexNextToken();
    }
    else
        entry = parseEntry(parse);
    if (!lexIsToken(CommaToken))
        return entry;
    TupleNode *tuple = newTupleNode(4);
    if (entry)  // a refused entry is NULL, already reported
        inodeLexCopy((INode*)tuple, entry);
    if (pieces) {
        for (uint32_t i = 0; i < pieces->used; ++i)
            nodesAdd(&tuple->elems, nodesGet(pieces, i));
    }
    else
        nodesAdd(&tuple->elems, entry);
    while (lexIsToken(CommaToken)) {
        lexNextToken();
        if (parseInterpIsEntry()) {
            pieces = parseInterpPieces(parse);
            for (uint32_t i = 0; i < pieces->used; ++i)
                nodesAdd(&tuple->elems, nodesGet(pieces, i));
            lexNextToken();
        }
        else
            nodesAdd(&tuple->elems, parseEntry(parse));
    }
    return (INode*)tuple;
}

// The each entries among the entries of a '<-' are lowered into blocks of the
// receiver's making, which hold their loops (contentsLower): two of them after a
// construction, which is first held in a variable, and one otherwise. Name
// resolution numbers the scopes of an each's variables as if inside those blocks.
static void parseEntryNest(INode *entries, uint16_t nest) {
    if (entries == NULL)  // the entry was refused: parseTerm reported it and gave NULL
        return;
    if (entries->tag == EachEntryTag)
        ((EntryNode*)entries)->nest = nest;
    else if (entries->tag == VTupleTag) {
        INode **elemp;
        uint32_t cnt;
        for (nodesFor(((TupleNode*)entries)->elems, cnt, elemp)) {
            if (*elemp && (*elemp)->tag == EachEntryTag)
                ((EntryNode*)*elemp)->nest = nest;
        }
    }
}

// After a construction inside a comma list -- an argument, a named value, an
// array literal's element, an entry -- '<-' takes one entry, since the comma
// after it belongs to the list: 'draw(List[i32]() <- (1, 2), x)' parenthesizes
// several, and 'f(Array[f32, 4]() <- fill 0.0)' needs nothing more.
// Anything else is returned as it is.
static INode *parseContentsAfter(ParseState *parse, INode *node) {
    if (!lexIsToken(LessDashToken) || !parseIsConstruction(node))
        return node;
    FnCallNode *append = newFnCallOpname(node, lessDashName, 2);
    append->flags |= FlagOpAssgn | FlagLvalOp;
    lexNextToken();
    INode *entry = parseEntry(parse);
    parseEntryNest(entry, 2);
    nodesAdd(&append->args, entry);
    return (INode*)append;
}

// Parse the append operator (<-) and the entries it is given, which run to
// the end of the statement
INode *parseAppend(ParseState *parse, INode *lval) {
    FnCallNode *node = newFnCallOpname(lval, lessDashName, 2);
    node->flags |= FlagOpAssgn | FlagLvalOp;
    lexNextToken();
    INode *entries = parseEntries(parse);
    parseEntryNest(entries, parseIsConstruction(lval) ? 2 : 1);
    nodesAdd(&node->args, entries);  // A list of entries is lowered at type check (contentsLower)
    return (INode*)node;
}

// Parse an assignment expression
INode *parseAssign(ParseState *parse) {
    // Prefix <- operator applies to 'this'
    if (lexIsToken(LessDashToken)) {
        return parseAppend(parse, (INode*)newNameUseNode(thisName));
    }

    return parseAssignFrom(parse, parseTuple(parse));
}

// The rest of an assignment expression whose left side is read
INode *parseAssignFrom(ParseState *parse, INode *lval) {
    switch (lex->toktype) {
    case AssgnToken:
    {
        lexNextToken();
        INode *rval = parseAnyExpr(parse);
        return (INode*)newAssignNode(NormalAssign, lval, rval);
    }

    case LAssgnToken:
    {
        lexNextToken();
        INode *rval = parseAnyExpr(parse);
        return (INode*)newAssignNode(LeftAssign, lval, rval);
    }

    case SwapToken:
    {
        lexNextToken();
        INode *rval = parseAnyExpr(parse);
        return (INode*)newSwapNode(lval, rval);
    }

    case PlusEqToken:
        return parseOpEq(parse, lval, plusEqName);
    case MinusEqToken:
        return parseOpEq(parse, lval, minusEqName);
    case MultEqToken:
        return parseOpEq(parse, lval, multEqName);
    case DivEqToken:
        return parseOpEq(parse, lval, divEqName);
    case RemEqToken:
        return parseOpEq(parse, lval, remEqName);
    case OrEqToken:
        return parseOpEq(parse, lval, orEqName);
    case AndEqToken:
        return parseOpEq(parse, lval, andEqName);
    case XorEqToken:
        return parseOpEq(parse, lval, xorEqName);
    case ShlEqToken:
        return parseOpEq(parse, lval, shlEqName);
    case ShrEqToken:
        return parseOpEq(parse, lval, shrEqName);
    case LessDashToken:
        return parseAppend(parse, lval);
    default:
        return lval;
    }
}

// This parses any kind of expression, including blocks, assignment or tuple
INode *parseAnyExpr(ParseState *parse) {
    return parseAssign(parse);
}
