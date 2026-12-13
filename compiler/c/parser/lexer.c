/** Lexer
 * @file
 *
 * The lexer divides up the source program into tokens, producing each for the parser on demand.
 * The lexer assumes UTF-8 encoding for the source program.
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "lexer.h"
#include "../ir/ir.h"
#include "../ir/nametbl.h"
#include "../shared/error.h"
#include "../shared/fileio.h"
#include "../shared/memory.h"
#include "../shared/timer.h"
#include "../shared/utf8.h"

#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <stdio.h>
#include <math.h>

// Global lexer state
Lexer *lex = NULL;        // Current lexer
int lexInHashCond = 0;    // A '#if' condition is being read (parsemeta.c)
int lexMetaDecl = 0;      // A meta variable is being declared (parsemeta.c)
uint32_t lexHashDropped = 0; // How many '#' words the lexer has reported and dropped

// A lexer block for a source, positioned at its start and not yet current.
//
// Every source gets its own block, never a recycled one. A block outlives
// parsing: each IR node stores the Lexer that was current when it was built and
// reads ->url from it whenever a diagnostic is reported, and conec.c reads
// ->fname off the program node to name its output files. So re-using a popped
// block rewrote the url out from under every node still pointing at it, and a
// diagnostic against an earlier module named a later module's file while
// echoing the earlier one's source line. For the same reason a line mark in a
// generated include file, which renames the file, starts a block of its own
// over the same text (lexLineMark).
Lexer *lexNew(char *src, char *url) {
    Lexer *newlex = (Lexer*) memAllocBlk(sizeof(Lexer));
    newlex->next = NULL;
    newlex->prev = NULL;

    // Skip over UTF8 Byte-order mark (BOM = U+FEFF) at start of source, if there
    if (*src=='\xEF' && *(src+1)=='\xBB' && *(src+2)=='\xBF')
        src += 3;

    // Initialize lexer's source info
    newlex->url = url;
    newlex->path = url;
    newlex->fname = fileName(url);
    newlex->source = src;

    // Initialize lexer context
    newlex->srcp = newlex->tokp = newlex->linep = src;
    newlex->linenbr = 1;
    newlex->flags = 0;
    newlex->prevend = src;
    newlex->prevlinep = src;
    newlex->prevlinenbr = 1;
    newlex->genat = NULL;
    newlex->gennames = NULL;
    newlex->ngennames = 0;
    newlex->cmtruns = (CmtRuns*)memAllocBlk(sizeof(CmtRuns));
    newlex->cmtruns->items = NULL;
    newlex->cmtruns->count = newlex->cmtruns->avail = 0;
    return newlex;
}

// Make a block lexNew built the current lexer, and read its first token
void lexPush(Lexer *newlex) {
    Lexer *prev = lex;
    lex = newlex;
    if (prev)
        prev->next = lex;
    lex->next = NULL;
    lex->prev = prev;

    // Prime the pump with the first token
    lexNextToken();
}

// Add a reserved identifier and its node to the global name table
Name *keyAdd(char *keyword, uint16_t toktype) {
    Name *sym;
    INode *node;
    sym = nametblFind(keyword, strlen(keyword));
    sym->node = node = (INode*)memAllocBlk(sizeof(INode));
    node->tag = KeywordTag;
    node->flags = toktype;
    return sym;
}

// Populate global name table with all reserved identifiers & their nodes
void keywordInit() {
    // Retired rather than reserved-ahead: the parser reports the statement it
    // began and skips it, which the reserved words' release to an identifier
    // below would turn into a cascade
    keyAdd("include", IncludeToken);
    keyAdd("import", ImportToken);
    keyAdd("extern", ExternToken);
    keyAdd("trust", TrustToken);
    keyAdd("pub", PubToken);
    keyAdd("static", StaticToken);
    keyAdd("macro", MacroToken);
    keyAdd("fn", FnToken);
    keyAdd("overload", OverloadToken);
    keyAdd("const", ConstToken);
    keyAdd("alias", AliasToken);
    // Retired like 'include': 'alias Name = type;' says what it said, and the
    // parser points it there
    keyAdd("typedef", TypedefToken);
    // The kinds a type declaration may be, and the modifier that makes one
    // abstract. 'trait' is not a kind of its own: written by itself it means
    // 'struct trait'. 'mod' is a built kind and 'mod trait' its abstraction;
    // 'actor' names a kind the grammar admits and the compiler does not build
    // yet, so that 'actor trait' can be written the day it arrives rather than
    // having to be designed then.
    keyAdd("struct", StructToken);
    keyAdd("unionc", UnionCToken);
    keyAdd("mod", ModToken);
    keyAdd("actor", ActorToken);
    keyAdd("trait", TraitToken);
    keyAdd("@opaque", OpaqueToken);
    keyAdd("@unsized", UnsizedToken);
    keyAdd("@mustUse", MustUseToken);
    keyAdd("@c", CAttrToken);
    keyAdd("@initpure", InitPureToken);
    keyAdd("@heldwrites", HeldWritesToken);
    keyAdd("@reshapes", ReshapesToken);
    keyAdd("@arenaheld", ArenaHeldToken);
    keyAdd("@noalias", NoAliasAttrToken);
    keyAdd("@needstrust", NeedsTrustToken);
    keyAdd("@intrinsic", IntrinsicAttrToken);
    keyAdd("@threadlocal", ThreadLocalToken);
    keyAdd("@workgroup", WorkgroupToken);
    keyAdd("@compute", ComputeAttrToken);
    keyAdd("@target", TargetAttrToken);
    keyAdd("extends", ExtendsToken);
    // Retired like 'include', and kept a keyword for the same reason: released
    // to an identifier, 'mixin Meter;' would read as a field named 'mixin' of
    // type Meter, and a body that took a trait in would quietly declare a field
    keyAdd("mixin", MixinToken);
    keyAdd("use", UseToken);
    keyAdd("but", ButToken);
    keyAdd("enum", EnumToken);
    keyAdd("return", RetToken);
    keyAdd("with", WithToken);
    keyAdd("if", IfToken);
    keyAdd("else", ElseToken);
    keyAdd("case", CaseToken);
    keyAdd("match", MatchToken);
    keyAdd("while", WhileToken);
    keyAdd("each", EachToken);
    keyAdd("in", InToken);
    keyAdd("by", ByToken);
    keyAdd("break", BreakToken);
    keyAdd("continue", ContinueToken);
    keyAdd("as", AsToken);
    keyAdd("is", IsToken);
    keyAdd("into", IntoToken);
    keyAdd("inline", InlineToken);
    keyAdd("where", WhereToken);
    // A construction, 'Point(1, 2)', and the permission of an
    // initializer's 'self', '&new'
    keyAdd("new", NewToken);
    // An allocation that may fail, 'trynew Rc[mut, Node](1)': an Option of the
    // reference, None when memory runs out
    keyAdd("trynew", TrynewToken);
    // A block whose '?' leaves the block with the failure, not the function,
    // and whose value is that failure or its own last value wrapped,
    // 'try { a? + b? }' (ir/exp/propagate.h)
    keyAdd("try", TryToken);
    // In an actor's behaviour, wait for what is awaited: the behaviour is cut
    // there, a seam where it returns to the actor's dispatcher
    keyAdd("await", AwaitToken);
    // In a function declared 'yields' (a generator), hand the caller a value
    // and wait to be resumed there (parser/parsegen.c)
    keyAdd("yield", YieldToken);
    // In an actor's method, the actor's own handle: 'self' is its state,
    // which never leaves it
    keyAdd("selfactor", SelfActorToken);
    // 'async fn' declares an actor's behaviour, a method its handle sends as
    // a message and its dispatcher runs later. 'async' means nothing alone,
    // and the parser says so where it stands without 'fn' (parseBehaviourWords)
    keyAdd("async", AsyncToken);

    keyAdd("void", VoidToken);
    keyAdd("nil", nilToken);
    // The null raw pointer, typed by the pointer type it is wanted as
    keyAdd("null", nullToken);
    keyAdd("true", trueToken);
    keyAdd("false", falseToken);
    keyAdd("undef", UndefToken);
    keyAdd("using", UsingToken);
    // The words a declaration begins with: 'let' never gives its name a new
    // value, 'var' may. 'imm' and 'mut' are permissions, written on references
    keyAdd("let", LetToken);
    keyAdd("var", VarToken);

    // The meta layer (parsemeta.c): '#' words, held in the name table with the
    // '#', as an attribute is held with its '@'. The vocabulary is closed, so any
    // other '#' word is reported where it is written (lexScanIdent), never read
    // as the start of code that is then deleted
    keyAdd("#if", HashIfToken);
    keyAdd("#elif", HashElifToken);
    keyAdd("#else", HashElseToken);
    keyAdd("#os", HashOsToken);
    keyAdd("#arch", HashArchToken);
    keyAdd("#debug", HashDebugToken);
    keyAdd("#defined", HashDefinedToken);
    keyAdd("#define", HashDefineToken);
    keyAdd("#embed", HashEmbedToken);
    keyAdd("#each", HashEachToken);
    keyAdd("#fields", HashFieldsToken);
    keyAdd("#size", HashSizeToken);
    keyAdd("#align", HashAlignToken);
    keyAdd("#name", HashNameToken);
    keyAdd("@reflect", ReflectToken);

    // Words the language claims but has not implemented yet. Holding them now
    // costs one rename in a program written today; letting a program bind one
    // costs that program a rewrite when the feature arrives.
    //
    // The first group is every keyword syntax-lexical.html already publishes as
    // reserved that is not a token above. 'self' and 'this' are on that list too
    // and are deliberately absent here: both already work, as a method's first
    // parameter and as a 'with' block's value, so they are implemented rather
    // than reserved.
    keyAdd("baseurl", ReservedToken);
    keyAdd("context", ReservedToken);
    keyAdd("selfmethod", ReservedToken);

    // The second group spells the syntax of features the reference describes but
    // syntax-lexical.html has not caught up with: safe-panics.html for error handling,
    // rec-generators.html for coroutines, conc-sharing.html for actors. 'actor' itself
    // is not here: it names a kind of declaration, so it is a token above and
    // the parser reports it where the declaration is written. 'panic' and
    // 'assert' are not here: they are core's functions, not syntax.
    keyAdd("throw", ReservedToken);
    keyAdd("catch", ReservedToken);
    keyAdd("spawn", ReservedToken);
}

// Initialize lexer
void lexInit(ConeOptions *opt) {
    fileSearchPaths = opt->package_search_paths;
    // An empty source for the lexer to stand on until the first file is read.
    // Its url is what a path the command line gives is found relative to
    lexPush(lexNew("", "init"));
    keywordInit();
}

// Inject an already-located source file into the lexer. Locating a file is the
// caller's, because the path is what the file registry is keyed by and what
// every diagnostic against the file names: it has to be in hand, and asked
// about, before the file is read
void lexInjectPath(char *path) {
    lexPush(lexLoadPath(path));
}

// Read an already-located source file into a block of its own that is not yet
// current. A module takes its position from its designated file's block before
// that file is parsed, and lexPush later makes the same block current, so the
// file is read once
Lexer *lexLoadPath(char *path) {
    timerBegin(LoadTimer);
    char *src = fileLoad(path);
    if (!src)
        errorExit(ExitNF, "Cannot read source file %s", path);

    timerBegin(ParseTimer);
    return lexNew(src, path);
}

// Restore previous lexer's stream
void lexPop() {
    if (lex)
        lex = lex->prev;
}

// Handle new line character: count it, and remember where the line starts.
// Indentation is not measured. The grammar has no use for it: a block is
// delimited by braces and a statement ends at ';', so a line's leading
// whitespace is formatting and nothing more.
char *lexNewLine(char *srcp) {
    srcp++;
    lex->linep = srcp;
    ++lex->linenbr;
    return srcp;
}

// ******  TOKEN-SPECIFIC LEXING **********

/** Can a diagnostic print the character at srcp between quotes, as itself?
 * Not a space, a control character or a byte that begins no UTF-8 character:
 * each would print as nothing visible, or raw, or split the message's line */
static int lexCharIsNameable(char *srcp) {
    unsigned char c = (unsigned char)*srcp;
    if (c <= ' ' || c == 0x7f)
        return 0;
    return c < 0x80 || utf8IsMultibyte(srcp);
}

/** Describe a character lexCharIsNameable refuses, other than a space or a
 * line's end, for a diagnostic to say in its place: a tab, a control character
 * by its value, or a byte that begins no UTF-8 character by its value */
static char *lexCharDescribe(char *srcp, char *buf, size_t size) {
    unsigned char c = (unsigned char)*srcp;
    if (c == '\t')
        return "a tab";
    if (c < 0x80)
        snprintf(buf, size, "the control character 0x%02X", c);
    else
        snprintf(buf, size, "the byte 0x%02X, which begins no UTF-8 character", c);
    return buf;
}

/** Is the character at srcp one a literal refuses to hold raw? Every control
 * character is, but a tab, which is content, and a line's end, which each kind
 * of literal treats in its own way */
static int lexIsRawControl(char *srcp) {
    unsigned char c = (unsigned char)*srcp;
    return (c < ' ' && c != '\0' && c != '\t' && c != '\n' && c != '\r') || c == 0x7f;
}

/** Refuse a raw control character in a literal, at the character itself. It
 * is invisible in an editor, so it is named by value, and the \x escape that
 * writes it visibly is offered */
static void lexRawControlError(char *srcp, char *literal) {
    char buf[64];
    char *tokp = lex->tokp;
    lex->tokp = srcp;
    errorMsgLex(ErrorBadTok, "A %s cannot hold %s raw, where it cannot be seen: write it as \\x%02X",
        literal, lexCharDescribe(srcp, buf, sizeof(buf)), (unsigned char)*srcp);
    lex->tokp = tokp;
}

/** Read the 'cnt' hex digits of a \x, \u or \U escape at srcp, just after its letter */
char *lexHexDigits(int cnt, char *srcp, uint64_t *val) {
    char *escp = srcp - 2;  // The escape's backslash
    int want = cnt;
    *val = 0;
    while (cnt--) {
        *val <<= 4;
        if (*srcp>='0' && *srcp<='9')
            *val += *srcp++ - '0';
        else if (*srcp>='A' && *srcp<='F')
            *val += *srcp++ - ('A' - 10);
        else if (*srcp>='a' && *srcp<='f')
            *val += *srcp++ - ('a' - 10);
        else {
            // A character that could have been meant as a digit is named. What
            // ends the escape short -- the source's end, the line's, a space, a
            // quote, any other control character, a byte that is no character --
            // is not: it would print as nothing, raw or as a bare quote. The
            // escape so far is named instead: backslash, letter and digits only
            if (lexCharIsNameable(srcp) && *srcp != '\'' && *srcp != '"')
                errorMsgLex(ErrorBadTok, "Invalid hexadecimal character '%.*s'", utf8ByteSkip(srcp), srcp);
            else
                errorMsgLex(ErrorBadTok, "Escape sequence '%.*s' is too short: '\\%c' takes %d hexadecimal digits",
                    (int)(srcp - escp), escp, escp[1], want);
            return srcp;
        }
    }
    return srcp;
}

/** Turn escape sequence into a single character */
char *lexScanEscape(char *srcp, uint64_t *charval) {
    switch (*++srcp) {
    case 'a': *charval = '\a'; return ++srcp;
    case 'b': *charval = '\b'; return ++srcp;
    case 'f': *charval = '\f'; return ++srcp;
    case 'n': *charval = '\n'; return ++srcp;
    case 'r': *charval = '\r'; return ++srcp;
    case 't': *charval = '\t'; return ++srcp;
    case 'v': *charval = '\v'; return ++srcp;
    case '\'': *charval = '\''; return ++srcp;
    case '\"': *charval = '\"'; return ++srcp;
    case '\\': *charval = '\\'; return ++srcp;
    case ' ': *charval = ' '; return ++srcp;
    case '0':
        // The null character. Cone has no octal escapes, so a digit after it
        // is refused rather than read as one: a C programmer's "\012" would
        // otherwise be a null, '1' and '2' without a word said. The digit is
        // left to be read as content
        *charval = '\0';
        if (*(srcp + 1) >= '0' && *(srcp + 1) <= '9')
            errorMsgLex(ErrorBadTok, "'\\0' may not be followed by a digit, since Cone has no octal escapes: a null character then '%c' is written '\\x00%c'",
                *(srcp + 1), *(srcp + 1));
        return ++srcp;
    case '\0': *charval = '\0'; return srcp;  // the source's end: stay on it
    case 'x': return lexHexDigits(2, ++srcp, charval);
    case 'u': return lexHexDigits(4, ++srcp, charval);
    case 'U': return lexHexDigits(8, ++srcp, charval);
    default:
        // A printable character is named. Anything else is described, never
        // printed: raw, a line's end would split the message across two lines
        if (lexCharIsNameable(srcp))
            errorMsgLex(ErrorBadTok, "Invalid escape sequence '%.*s'", utf8ByteSkip(srcp), srcp);
        else if (*srcp == '\n' || (*srcp == '\r' && *(srcp + 1) == '\n'))
            errorMsgLex(ErrorBadTok, "Invalid escape sequence: a backslash at the end of a line");
        else {
            char buf[64];
            errorMsgLex(ErrorBadTok, "Invalid escape sequence: a backslash followed by %s",
                lexCharDescribe(srcp, buf, sizeof(buf)));
        }
        *charval = *srcp++;
        // A new-line taken here is a line passed, and counted as one. A CRLF
        // line end is not taken whole: its new-line is left, and counted, where
        // any other is
        if (*charval == '\n') {
            ++lex->linenbr;
            lex->linep = srcp;
        }
        return srcp;
    }
}

/** Tokenize a lifetime annotation or character literal */
void lexScanChar(char *srcp) {
    char *srcbeg = srcp;
    lex->tokp = srcp++;

    // An invariant lifetime, ''=a': the quote, '=', a name. ''='' stays the
    // character literal it always was, since a letter follows no '=' there.
    if (*srcp == '=' && isalpha(srcp[1])) {
        char *namep = srcp + 1;
        while (isalnum(*namep))
            ++namep;
        if (*namep != '\'' && !(*namep & 0x80)) {
            lex->val.ident = nametblFind(srcbeg, namep - srcbeg);
            lex->toktype = LifetimeToken;
            lex->srcp = namep;
            lifeInvariantSeen = 1;
            return;
        }
    }

    // Assume we have a lifetime variable if it starts with a letter, not followed by close single quote
    if (isalpha((unsigned char)*srcp) && *(srcp+1)!='\'') {
        while (isalnum((unsigned char)*srcp))
            ++srcp;
        // Accept it if next char is non-single quote punctuation
        if (*srcp != '\'' && !(*srcp & 0x80)) {
            lex->val.ident = nametblFind(srcbeg, srcp - srcbeg);
            lex->toktype = LifetimeToken;
            lex->srcp = srcp;
            return;
        }
        // This is not a lifetime variable. Reset to try it as a character literal
        srcp = lex->tokp;
    }

    // The literal's own line: a backslash before a line's end counts that line
    // before the literal is finished, and what is said of the literal is said
    // at its opening quote
    uint32_t toklinenbr = lex->linenbr;
    char *toklinep = lex->linep;

    // Obtain a single character/unicode (possibly escaped)
    int errsbefore = errors;
    if (*srcp == '\\')
        srcp = lexScanEscape(srcp, &lex->val.uintlit);
    // A raw line end is refused: '\n' and '\r' are how those characters are
    // written. The literal ends where its line does, and the scan stays on the
    // line end, so it is counted where any other is
    else if (*srcp == '\n' || *srcp == '\r') {
        if (*srcp == '\r' && *(srcp + 1) != '\n')
            errorMsgLex(ErrorBadTok, "A character literal cannot hold a raw carriage return: write '\\r'");
        else
            errorMsgLex(ErrorBadTok, "A character literal cannot hold a line's end: write a new-line as '\\n'");
        lex->val.uintlit = *srcp;
        lex->langtype = (INode*)charType;
        lex->toktype = IntLitToken;
        lex->srcp = srcp;
        return;
    }
    // A raw tab is the character 9. Any other raw control character is
    // refused, and taken as its value so that the literal still closes
    else if (*srcp) {
        if (lexIsRawControl(srcp))
            lexRawControlError(srcp, "character literal");
        // A character written as itself is its code point, whatever its length
        // in UTF-8. A byte that begins no UTF-8 character is refused
        if ((unsigned char)*srcp >= 0x80 && utf8IsMultibyte(srcp)) {
            lex->val.uintlit = utf8GetCode(srcp);
            srcp += utf8ByteSkip(srcp);
        }
        else if ((unsigned char)*srcp >= 0x80) {
            errorMsgLex(ErrorBadTok, "A character literal holds the byte 0x%02X, which begins no UTF-8 character",
                (unsigned char)*srcp);
            lex->val.uintlit = 0xFFFD;
            // A lead byte cut short takes the continuation bytes it did get with
            // it, so the literal still closes where it was meant to
            if ((unsigned char)*srcp++ >= 0xC0)
                while (((unsigned char)*srcp & 0xC0) == 0x80)
                    ++srcp;
        }
        else
            lex->val.uintlit = *srcp++;
    }
    else
        lex->val.uintlit = '\0';  // the source's end: stay on it

    // If following character is end quote, return as a character literal: a char
    if (*srcp == '\'')
    {
        srcp++;
        // A char is a Unicode scalar value: no surrogate, nothing past U+10FFFF.
        // It is refused, and taken as the replacement character so that the
        // literal still has a value
        // (A literal already refused, a bad escape in it say, is not refused twice.)
        if (lex->val.uintlit > 0x10FFFF || (lex->val.uintlit >= 0xD800 && lex->val.uintlit <= 0xDFFF)) {
            if (errors == errsbefore)
                errorMsgLex(ErrorBadTok, "U+%04llX is no Unicode scalar value, so no char: a surrogate (U+D800 to U+DFFF) and anything past U+10FFFF is refused",
                    (unsigned long long)lex->val.uintlit);
            lex->val.uintlit = 0xFFFD;
        }
        // The 'u' suffix widened a character literal to a u32. A character literal
        // is a char now, which converts explicitly: 'u32.from(c)'
        if (*srcp == 'u' && !isalnum((unsigned char)srcp[1]) && srcp[1] != '_') {
            errorMsgLex(ErrorBadTok, "A character literal has no 'u' suffix: it is a char. Its code point is 'u32.from(c)'");
            srcp++;
        }
        lex->langtype = (INode*)charType;
        lex->toktype = IntLitToken;
        lex->srcp = srcp;
        return;
    }

    // Not a recognizable token. Skip forward, error and pretend we have a char literal anyway
    while (*srcp && *srcp != '\n') {
        if (*srcp == '\'') {
            ++srcp;
            break;
        }
        ++srcp;
    }
    uint32_t endlinenbr = lex->linenbr;
    char *endlinep = lex->linep;
    lex->linenbr = toklinenbr;
    lex->linep = toklinep;
    errorMsgLex(ErrorBadTok, "Invalid lifetime or too-long character literal");
    lex->linenbr = endlinenbr;
    lex->linep = endlinep;
    lex->langtype = (INode*)charType;
    lex->toktype = IntLitToken;
    lex->srcp = srcp;
}

// Is this the end of a line: a new-line, or a carriage return and new-line?
// Returns the number of characters the end of line takes, or 0.
static int lexEolLen(char *srcp) {
    if (*srcp == '\n')
        return 1;
    if (*srcp == '\r' && *(srcp + 1) == '\n')
        return 2;
    return 0;
}

// Pass over the margin at the start of a multi-line string literal's line: the
// closing quote's whitespace, 'marginlen' spaces and tabs at 'margin'. A line
// that holds only spaces and tabs is an empty line, whatever it holds, so the
// scan goes straight to its end. Every other line must begin with the margin
// exactly, the same characters in the same order and not just as many, and one
// that does not is refused at the first character that differs. It is then
// read as though it began with as much of the margin as it has white space for.
static char *lexStringMargin(char *srcp, char *margin, uint32_t marginlen) {
    char *blankp = srcp;
    while (*blankp == ' ' || *blankp == '\t')
        ++blankp;
    if (lexEolLen(blankp))
        return blankp;

    uint32_t len = 0;
    while (len < marginlen && srcp[len] == margin[len])
        ++len;
    if (len < marginlen) {
        uint32_t spaces = 0;
        for (uint32_t i = 0; i < marginlen; ++i)
            spaces += margin[i] == ' ';
        char *tokp = lex->tokp;
        lex->tokp = srcp + len;
        if (spaces == marginlen)
            errorMsgLex(ErrorBadTok, "A multi-line string literal's line must begin with the closing quote's indentation: %u space%s",
                marginlen, marginlen == 1 ? "" : "s");
        else if (spaces == 0)
            errorMsgLex(ErrorBadTok, "A multi-line string literal's line must begin with the closing quote's indentation: %u tab%s",
                marginlen, marginlen == 1 ? "" : "s");
        else
            errorMsgLex(ErrorBadTok, "A multi-line string literal's line must begin with the closing quote's indentation: the same %u spaces and tabs, in the same order",
                marginlen);
        lex->tokp = tokp;
        while (len < marginlen && (srcp[len] == ' ' || srcp[len] == '\t'))
            ++len;
    }
    return srcp + len;
}

// Skip past the end of line at srcp, counting it, then past the margin of the
// multi-line string literal's line that follows.
static char *lexStringNewLine(char *srcp, char *margin, uint32_t marginlen) {
    srcp += lexEolLen(srcp);
    ++lex->linenbr;
    lex->linep = srcp;
    return lexStringMargin(srcp, margin, marginlen);
}

// A string literal whose opening quote ends its line is a multi-line string
// literal (doc/manual/syntax-lexical.html#multiline, "Multi-line String Literals"). The
// end of line after the opening quote is not content. The closing quote must
// begin a later line, after any spaces or tabs, and those are the literal's
// margin: a content line of nothing but spaces and tabs is an empty line, and
// every other must begin with the margin exactly, which is stripped (the Swift
// and C# rule, Jon's ruling of 24 September 2026). Each content line's end of
// line becomes one new-line character, whether written LF or CRLF, unless a
// backslash precedes it, which joins the line to the next.
//
// An interpolated string, $"moved {n} files", is read the same way, with '{{' and
// '}}' for the braces and a brace's expression left as source for the parser (an
// InterpToken). The text between expressions is read exactly as a plain
// literal's is.

// The close brace of the expression whose open brace p follows, or NULL where
// none closes it. Strings and characters inside are stepped over, so a brace or
// a quote in them closes nothing.
static char *lexInterpSkipStr(char *p, int interp);

// The place after the raw or triple-quoted literal that begins at p ('r' of
// r"..." and r`...`, or the first of three quotes), or NULL where none begins
// there or its closer never comes. A triple-quoted literal closes on the last
// three of the run of quotes that ends it; only the cooked kind has escapes.
static char *lexInterpSkipRawOrTriple(char *p) {
    int raw = 0;
    if (*p == 'r' && (p[1] == '"' || p[1] == '`') && (p == lex->source
        || !(isalnum((unsigned char)p[-1]) || p[-1] == '_' || ((unsigned char)p[-1] & 0x80)))) {
        raw = 1;
        ++p;
    }
    else if (p > lex->source && p[-1] == '$')
        return NULL;  // $" opens an interpolated string
    char delim = *p;
    int triple = delim == '"' && p[1] == '"' && p[2] == '"';
    if (!raw && !triple)
        return NULL;
    if (!triple) {
        for (++p; *p; ++p)
            if (*p == delim)
                return p + 1;
        return NULL;
    }
    p += 3;
    while (*p) {
        if (!raw && *p == '\\' && p[1])
            p += 2;
        else if (p[0] == '"' && p[1] == '"' && p[2] == '"') {
            while (p[3] == '"')
                ++p;
            return p + 3;
        }
        else
            ++p;
    }
    return NULL;
}

static char *lexInterpSkipBraces(char *p) {
    int depth = 1;
    while (*p) {
        char *lit = (*p == '"' || *p == 'r') ? lexInterpSkipRawOrTriple(p) : NULL;
        if (lit) {
            p = lit;
            continue;
        }
        if (*p == '"')
            p = lexInterpSkipStr(p + 1, p > lex->source && p[-1] == '$');
        else if (*p == '\'' && p[1] == '\\') {
            // '\n', '\'', '\u{..}'
            p += 2;
            while (*p && *p != '\'' && *p != '\n')
                ++p;
            if (*p == '\'')
                ++p;
            continue;
        }
        else if (*p == '\'' && p[1] && p[1] != '\'' && p[1] != '\n') {
            // 'x', 'é': a character literal; 'a (a lifetime) has no closing quote
            char *q = p + 2;
            while (((unsigned char)*q & 0xC0) == 0x80)
                ++q;
            p = *q == '\'' ? q + 1 : p + 1;
            continue;
        }
        else if (*p == '{') {
            ++depth;
            ++p;
        }
        else if (*p == '}') {
            if (--depth == 0)
                return p;
            ++p;
        }
        else
            ++p;
        if (p == NULL)
            return NULL;
    }
    return NULL;
}

// The place after the closing quote of the string whose opening quote p follows,
// or NULL where it has none. Inside an interpolated string a brace's expression
// is stepped over whole.
static char *lexInterpSkipStr(char *p, int interp) {
    while (*p) {
        if (*p == '\\' && p[1])
            p += 2;
        else if (*p == '"')
            return p + 1;
        else if (interp && *p == '{') {
            if (p[1] == '{')
                p += 2;
            else {
                p = lexInterpSkipBraces(p + 1);
                if (p == NULL)
                    return NULL;
                ++p;
            }
        }
        else
            ++p;
    }
    return NULL;
}

// A string literal is opened by one delimiter, or by three double quotes
// (dlen), after an optional 'r' (raw: no escape sequences, a backslash is
// text) or '$' (interpolated); doc/manual/syntax-lexical.html#string. A
// literal opened by three quotes is closed by the last three of the run of
// quotes that ends it, so '""""Happy Birthday!""""' holds "Happy Birthday!"
// with its quotes. The delimiter is '"', or a backtick for r`...`. srcp is
// the literal's first character.
static void lexScanStr(char *srcp, int interp, int raw, char delim, int dlen) {
    uint64_t uchar;
    int prefix = (interp || raw ? 1 : 0) + dlen;  // bytes before the content
    lex->tokp = srcp;
    srcp += prefix;
    int multiline = lexEolLen(srcp) != 0;
    char *margin = srcp;
    uint32_t marginlen = 0;
    char *badbrace = NULL;    // An open brace that never closes
    uint32_t nbraces = 0;

    // Conservatively count the size of the string: the bytes of source up to
    // the closing quote, found as the build below finds it, by stepping over
    // each escape sequence whole, so an escaped quote never ends the count
    // early. Nothing the build reads yields more bytes than it takes: an
    // escape sequence, a line's end, a control character, each is at most as
    // long in the string as in the source.
    char *endp = srcp;
    while (*endp && !(*endp == delim && (dlen == 1 || (endp[1] == delim && endp[2] == delim)))) {
        if (!raw && *endp == '\\' && *(endp + 1))
            ++endp;
        else if (interp && *endp == '{') {
            if (endp[1] == '{')
                ++endp;
            else {
                char *close = lexInterpSkipBraces(endp + 1);
                if (close == NULL) {
                    // Reported at the brace by the build below; the literal ends at the
                    // first quote after the brace on its line, or with the line, so
                    // the rest of the file is read as it would have been
                    badbrace = endp;
                    while (*endp && *endp != '"' && *endp != '\n') {
                        if (*endp == '\\' && endp[1] && endp[1] != '\n')
                            ++endp;
                        ++endp;
                    }
                    break;
                }
                ++nbraces;
                endp = close;
            }
        }
        ++endp;
    }
    // The last three quotes of a longer run close a triple-quoted literal
    if (dlen == 3 && *endp == delim)
        while (endp[3] == delim)
            ++endp;
    uint32_t srclen = (uint32_t)(endp - srcp);

    // No closing quote before the source's end. Reported here, at the opening
    // quote, before the build below counts the lines the literal runs over
    if (*endp != delim && !badbrace)
        errorMsgLex(ErrorBadTok, "String literal is never closed: no closing quote before the end of the file");
    // Text follows the opening quote and the literal runs on to another line.
    // The manual's multi-line literal ends its line right after the opening
    // quote, so this is neither that nor a one-line literal. Reported at the
    // opening quote, before the build counts the lines; the build below still
    // reads the literal as it always has, so the rest of the file lexes as before
    else if (!multiline) {
        for (char *p = srcp; p < endp; ++p) {
            if (!raw && *p == '\\' && p + 1 < endp) {
                // An escape is stepped over whole, as the count above does. A
                // backslash at a line's end is an error of its own (the build
                // below reports it), and one mistake gets one diagnostic
                if (lexEolLen(p + 1))
                    break;
                ++p;
            }
            else if (interp && *p == '{') {
                // A brace's expression may run over lines
                if (p[1] == '{')
                    ++p;
                else {
                    char *close = lexInterpSkipBraces(p + 1);
                    if (close)
                        p = close;
                }
            }
            else if (*p == '\n') {
                errorMsgLex(ErrorBadTok, "Text after the opening quote of a multi-line string literal must start on the next line: end the line right after the opening quote, or write a one-line string and spell a line's end as '\\n'");
                break;
            }
        }
    }

    if (multiline) {
        // The closing quote's indentation, which must be all its line holds before it
        if (*endp == delim) {
            char *linebeg = endp;
            while (*(linebeg - 1) == ' ' || *(linebeg - 1) == '\t')
                --linebeg;
            if (*(linebeg - 1) == '\n') {
                margin = linebeg;
                marginlen = (uint32_t)(endp - linebeg);
            }
            else
                errorMsgLex(ErrorBadTok, "A multi-line string literal's closing quote must begin its line");
        }
    }

    // Build string literal
    char *newp = memAllocStr(NULL, srclen + (interp ? nbraces + 2 : 0));
    srclen = 0;
    lex->val.strlit = newp;
    InterpLit *ilit = NULL;
    uint32_t iparts = 0;
    char *segstart = newp;
    if (interp) {
        ilit = (InterpLit*)memAllocBlk(sizeof(InterpLit) + sizeof(InterpPart) * (2 * nbraces + 1));
        lex->val.interp = ilit;
    }
    srcp = lex->tokp + prefix;
    if (multiline)
        srcp = lexStringNewLine(srcp, margin, marginlen);  // the opening quote's end of line is not content
    while (*srcp && !(*srcp == delim && (dlen == 1 || srcp == endp))) {
        if (interp && *srcp == '{' && srcp[1] != '{') {
            // A brace's expression: the text before it ends as a part of its own
            char *close = badbrace == srcp ? NULL : lexInterpSkipBraces(srcp + 1);
            if (close == NULL) {
                char *tokp = lex->tokp;
                lex->tokp = srcp;
                errorMsgLex(ErrorInterpBrace, "This '{' opens an expression in an interpolated string, but no '}' closes it. For a brace in the text, write '{{'.");
                lex->tokp = tokp;
                srcp = endp;
                break;
            }
            if (newp > segstart) {
                *newp++ = '\0';
                ilit->parts[iparts].text = segstart;
                ilit->parts[iparts].len = (uint32_t)(newp - 1 - segstart);
                ilit->parts[iparts].exprp = NULL;
                ++iparts;
                segstart = newp;
            }
            char *ep = srcp + 1;
            while (ep < close && (*ep == ' ' || *ep == '\t' || *ep == '\r' || *ep == '\n'))
                ++ep;
            if (ep == close) {
                char *tokp = lex->tokp;
                lex->tokp = srcp;
                errorMsgLex(ErrorInterpBrace, "Nothing between the braces of this interpolation: put an expression between '{' and '}'. For a brace in the text, write '{{'.");
                lex->tokp = tokp;
            }
            else {
                InterpPart *part = &ilit->parts[iparts++];
                part->text = NULL;
                part->len = 0;
                part->exprp = srcp + 1;
                part->exprend = close;
                part->linep = lex->linep;
                part->linenbr = lex->linenbr;
            }
            // The expression's lines are counted as they pass
            for (char *p = srcp; p < close; ++p)
                if (*p == '\n') {
                    ++lex->linenbr;
                    lex->linep = p + 1;
                }
            srcp = close + 1;
            continue;
        }
        if (interp && (*srcp == '{' || *srcp == '}')) {
            if (srcp[1] == *srcp) {  // '{{' and '}}' are the brace itself
                *newp++ = *srcp;
                srclen++;
                srcp += 2;
            }
            else {
                char *tokp = lex->tokp;
                lex->tokp = srcp++;
                errorMsgLex(ErrorInterpBrace, "A '}' with no '{' before it in an interpolated string. For a brace in the text, write '}}'.");
                lex->tokp = tokp;
            }
            continue;
        }
        if (multiline) {
            // A line's end is a new-line in the content; a backslash before it joins the lines
            if (lexEolLen(srcp)) {
                *newp++ = '\n';
                srclen++;
                srcp = lexStringNewLine(srcp, margin, marginlen);
                continue;
            }
            if (!raw && *srcp == '\\' && lexEolLen(srcp + 1)) {
                srcp = lexStringNewLine(srcp + 1, margin, marginlen);
                continue;
            }
        }

        // A tab is content. Any other control character is refused, since it
        // cannot be seen, and left out. A literal that spans lines without
        // being a multi-line one drops each line's end, its carriage return
        // included, and the spaces and tabs that begin the next line; every
        // line is counted, a blank one too
        if ((unsigned char)*srcp < ' ' || *srcp == 0x7f) {
            if (*srcp == '\t') {
                *newp++ = *srcp++;
                srclen++;
            }
            else if (*srcp == '\n') {
                srcp = lexNewLine(srcp);
                while (*srcp == ' ' || *srcp == '\t')
                    ++srcp;
            }
            else if (*srcp == '\r')
                ++srcp;
            else {
                lexRawControlError(srcp, "string literal");
                ++srcp;
            }
            continue;
        }

        // Copy over next byte or an escaped character
        if (raw || *srcp != '\\') {
            *newp++ = *srcp++; // Works for utf8-encoded characters as well
            srclen++;
        }
        else {
            // Handle escaped character(s), including unicode
            int isUnicode = *(srcp + 1) == 'u' || *(srcp + 1) == 'U';
            srcp = lexScanEscape(srcp, &uchar);
            if (!isUnicode || uchar < 0x80) {
                *newp++ = (unsigned char)uchar;
                srclen++;
            }
            else if (uchar<0x800) {
                *newp++ = 0xC0 | (unsigned char)(uchar >> 6);
                *newp++ = 0x80 | (uchar & 0x3f);
                srclen+=2;
            }
            else if (uchar<0x10000) {
                *newp++ = 0xE0 | (unsigned char)(uchar >> 12);
                *newp++ = 0x80 | ((uchar >> 6) & 0x3F);
                *newp++ = 0x80 | (uchar & 0x3f);
                srclen+=3;
            }
            else if (uchar<0x110000) {
                *newp++ = 0xF0 | (unsigned char)(uchar >> 18);
                *newp++ = 0x80 | ((uchar >> 12) & 0x3F);
                *newp++ = 0x80 | ((uchar >> 6) & 0x3F);
                *newp++ = 0x80 | (uchar & 0x3f);
                srclen+=4;
            }
        }
    }
    *newp = '\0';  // Backstop with null to be careful
    if (*srcp == delim)
        srcp += dlen;  // Move past the terminating delimiter

    lex->strlen = srclen;  // Count of all characters of string, except final null char.
    lex->srcp = srcp;
    if (!interp) {
        lex->toktype = StringLitToken;
        return;
    }
    if (newp > segstart) {
        ilit->parts[iparts].text = segstart;
        ilit->parts[iparts].len = (uint32_t)(newp - segstart);
        ilit->parts[iparts].exprp = NULL;
        ++iparts;
    }
    ilit->nparts = iparts;
    lex->toktype = InterpToken;
}

void lexScanString(char *srcp) {
    // Three double quotes open a literal of the triple-quoted kind
    lexScanStr(srcp, 0, 0, '"', srcp[1] == '"' && srcp[2] == '"' ? 3 : 1);
}

// Convert ascii float number to double float
double lexToFloat(char *srcp, char *srcend) {
    // Copy ascii literal to number, stripping out underscores
    char number[1000];
    if (srcend - srcp > 999)
        srcend = srcp + 999; // avoid overflow
    char *nbrp = number;
    while (srcp < srcend) {
        if (*srcp != '_')
            *nbrp++ = *srcp;
        ++srcp;
    }
    *nbrp = '\0';

    return atof(number);
}

/** Does the '.' at p, read straight after integer digits, start a member access
 * rather than a decimal point? It does when a name follows (a letter, '_' or a
 * UTF-8 lead byte). In a hex literal the letters a-f are digits, so a name that
 * is hex digits only starts a member access too, unless the 'p' of a hex float's
 * exponent follows them: '0x1.Ep2' is a float, '0x1f.abs' a call on 0x1f.
 * A decimal's float suffix is no name: '0.f', '1.f32' and '1.f64' stay floats. */
static int lexDotStartsMember(char *p, uint64_t base) {
    char *q = p + 1;
    if (!((*q>='a' && *q<='z') || (*q>='A' && *q<='Z') || *q=='_' || (unsigned char)*q>=0x80))
        return 0;
    if (base == 10) {
        // '0.f', '0.f32': the point and a float suffix, which is a float
        // literal and not a call of a method named f or f32
        char *r = q + 1;
        if (*q=='f') {
            if ((r[0]=='3' && r[1]=='2') || (r[0]=='6' && r[1]=='4'))
                r += 2;
            if (!((*r>='a' && *r<='z') || (*r>='A' && *r<='Z') || (*r>='0' && *r<='9') || *r=='_' || (unsigned char)*r>=0x80))
                return 0;
        }
    }
    if (base == 16) {
        char *r = q;
        while ((*r>='0' && *r<='9') || (*r>='a' && *r<='f') || (*r>='A' && *r<='F') || *r=='_')
            r++;
        if (*r=='p' || *r=='P')
            return 0;
    }
    return 1;
}

/** Report a malformed binary or octal literal at the character that makes it so.
 * Errors name the token's start, so the position is moved to 'at' for the report
 * and put back; the token's own start is where its node is positioned. */
static void lexRadixError(int code, char *at, const char *msg, const char *radix, char *srcbeg) {
    int octal = *radix == 'o';
    lex->tokp = at;
    if (code == ErrorRadixDigit && msg == NULL)
        errorMsgLex(code, "%s %s literal needs at least one %s digit after its '%.2s' prefix",
            octal ? "An" : "A", radix, radix, srcbeg);
    else if (code == ErrorRadixDigit)
        errorMsgLex(code, "'%c' is not %s %s digit; %s %s literal holds only %s", *at,
            octal ? "an" : "a", radix, octal ? "an" : "a", radix, octal ? "0 to 7" : "0 and 1");
    else
        errorMsgLex(code, "%s %s literal is a whole number and takes no %s",
            octal ? "An" : "A", radix, msg);
    lex->tokp = srcbeg;
}

/** Tokenize an integer or floating point number */
void lexScanNumber(char *srcp) {

    char *srcbeg;        // Pointer to the start of the token
    uint64_t base;        // Radix for integer (2, 8, 10 or 16)
    uint64_t intval;    // Calculated integer value for integer literal
    uint64_t digit;     // Value of the digit being accumulated
    char isFloat;        // nonzero when number token is a float, 'e' when in exponent
    char overflow;      // nonzero once the digits no longer fit in intval
    char badRadix = '\0';   // nonzero once a binary or octal literal has been reported
    char badDecimalP = '\0';  // nonzero once a decimal literal's 'p' exponent has been reported
    int ndigits = 0;     // digits taken after a binary or octal prefix
    const char *radix = NULL;  // "binary" or "octal" for those literals

    lex->tokp = srcbeg = srcp;

    // A number right after '.' names a tuple field, so it is an integer only:
    // a following '.' starts the next member access ('t.1.0' is field 0 of
    // field 1, not the float 1.0) and no exponent is read
    char afterDot = lex->toktype == DotToken;

    // A leading zero may indicate a non-base 10 number
    base = 10;
    if (*srcp=='0' && (*(srcp+1)=='x' || *(srcp+1)=='X')) {
        base = 16;
        srcp += 2;
    }
    else if (*srcp=='0' && (*(srcp+1)=='b' || *(srcp+1)=='B')) {
        base = 2;
        radix = "binary";
        srcp += 2;
    }
    else if (*srcp=='0' && (*(srcp+1)=='o' || *(srcp+1)=='O')) {
        base = 8;
        radix = "octal";
        srcp += 2;
    }

    // Validate and process remaining numeric digits
    isFloat = '\0';
    overflow = '\0';
    intval = 0;
    while (1) {
        // Only one exponent allowed. In a hex literal 'e' and 'E' are digits,
        // so only 'p' or 'P' can begin its exponent. A binary or octal literal has
        // none: its 'e' is not a digit, so an 'e' that a digit follows is an exponent
        // written where there can be none, and so is a 'p'. A decimal literal has
        // none either, 'p' being the hexadecimal exponent (Jon 28 Oct 2026, ruled
        // 1 Nov): a 'p' with digits after it is refused, once, and still read as the
        // exponent it was meant for, so the literal ends where it should
        int expDigit = (srcp[1]>='0' && srcp[1]<='9') || ((srcp[1]=='-' || srcp[1]=='+') && srcp[2]>='0' && srcp[2]<='9');
        int decimalP = base==10 && (*srcp=='p' || *srcp=='P') && expDigit;
        if (!afterDot && isFloat!='e' && ((base==10 && (*srcp=='e' || *srcp=='E')) || decimalP
            || (base!=10 && (*srcp=='p' || *srcp=='P'))
            || (radix && (*srcp=='e' || *srcp=='E') && expDigit))) {
            if (decimalP && !badDecimalP) {
                lex->tokp = srcp;
                errorMsgLex(ErrorRadixFloat, "A decimal literal takes its exponent with 'e': 'p' begins the exponent of a hexadecimal literal");
                lex->tokp = srcbeg;
                badDecimalP = '\1';
            }
            if (radix && !badRadix) {
                lexRadixError(ErrorRadixFloat, srcp, "exponent", radix, srcbeg);
                badRadix = '\1';
            }
            isFloat = 'e';
            if (*++srcp == '-' || *srcp == '+')
                srcp++;
            continue;
        }
        // Handle characters in a suspected integer
        // Decimal point means it is floating point after all
        if (*srcp=='.') {
            if (afterDot)
                break;
            // A float takes one decimal point, and none after its exponent: a
            // further '.' is the next member access ('5.0.sqrt()', '1e2.sqrt()')
            if (isFloat)
                break;
            // However, double periods is not floating point, but that subsequent token is range op
            if (*(srcp+1)=='.')
                break;
            // A '.' after integer digits and before a name is a method call
            // ('4.sqrt()', '3.e5'), not a decimal point; '3.' alone is a float
            if (lexDotStartsMember(srcp, base))
                break;
            if (radix && !badRadix) {
                lexRadixError(ErrorRadixFloat, srcp, "fraction", radix, srcbeg);
                badRadix = '\1';
            }
            srcp++;
            isFloat = '.';
            continue;
        }
        // Extract a number digit value from the character
        if (*srcp>='0' && *srcp<='9') {
            digit = *srcp - '0';
            // A digit the radix does not have is refused where it stands, and the
            // scan goes on through the rest of the number so one literal is
            // reported once
            if (radix && digit >= base && !badRadix) {
                lexRadixError(ErrorRadixDigit, srcp, radix, radix, srcbeg);
                badRadix = '\1';
            }
            srcp++;
            ndigits++;
        }
        else if (*srcp=='_') {
            srcp++;
            continue;
        }
        // A hex float's exponent is written in decimal digits, so a letter after
        // it is no digit: the 'f' of '0x1.8p1f' is the float suffix, not part of it
        else if (base==16 && isFloat!='e' && *srcp>='A' && *srcp<='F')
            digit = *srcp++ - 'A'+10;
        else if (base==16 && isFloat!='e' && *srcp>='a' && *srcp<='f')
            digit = *srcp++ - 'a'+10;
        else
            break;
        if (radix && digit >= base)
            digit = 0;
        // Accumulate the digit unless it would carry past 64 bits. The digits
        // are still consumed so the token ends where it should, and an integer
        // that overflowed is reported once, below, once its suffix is known.
        if (intval > (UINT64_MAX - digit) / base)
            overflow = '\1';
        else if (!overflow)
            intval = intval*base + digit;
    }

    // A binary or octal literal needs a digit. The report is at the prefix's
    // letter: the character after it may be a space or the line's end
    if (radix && !badRadix && ndigits == 0) {
        lexRadixError(ErrorRadixDigit, srcbeg + 1, NULL, radix, srcbeg);
        badRadix = '\1';
    }

    // Process number's explicit type as part of the token
    if (*srcp=='f') {
        // A float suffix on a binary or octal literal would make it the float read
        // from its own spelling, which is no number
        if (radix && !badRadix) {
            lexRadixError(ErrorRadixFloat, srcp, "float suffix", radix, srcbeg);
            badRadix = '\1';
        }
        isFloat = 'f';
        lex->langtype = (INode*)f32Type;
        if (*(++srcp)=='6' && *(srcp+1)=='4') {
            lex->langtype = (INode*)f64Type;
            srcp += 2;
        }
        else if (*srcp=='3' && *(srcp+1)=='2')
            srcp += 2;
    } else if ((*srcp=='i' || *srcp=='u') && isFloat) {
        // A fraction or an exponent makes the number a float, which no integer
        // suffix can type: generation would build a float constant of an integer type
        errorMsgLex(ErrorBadTok, "A number written with a fraction or an exponent is a float, so it cannot take an integer suffix ('%c...'): use an 'f32' or 'f64' suffix, or none, or write a whole number.", *srcp);
        while (isalnum((unsigned char)*srcp) || *srcp=='_')
            srcp++;
        lex->langtype = unknownType;
    } else if (*srcp=='i') {
        lex->langtype = (INode*)i32Type;
        if (*(++srcp)=='8') {        
            srcp++; lex->langtype = (INode*)i8Type;
        } else if (*srcp=='1' && *(srcp+1)=='6') {
            srcp += 2; lex->langtype = (INode*)i16Type;
        } else if (*srcp=='3' && *(srcp+1)=='2') {
            srcp += 2;
        } else if (*srcp=='6' && *(srcp+1)=='4') {
            srcp += 2; lex->langtype = (INode*)i64Type;
        } else if (strncmp(srcp, "size", 4)==0) {
            srcp += 4; lex->langtype = (INode*)isizeType;
        }
    } else if (*srcp=='u') {
        lex->langtype = (INode*)u32Type;
        if (*(++srcp)=='8') {        
            srcp++; lex->langtype = (INode*)u8Type;
        } else if (*srcp=='1' && *(srcp+1)=='6') {
            srcp += 2; lex->langtype = (INode*)u16Type;
        } else if (*srcp=='3' && *(srcp+1)=='2') {
            srcp += 2;
        } else if (*srcp=='6' && *(srcp+1)=='4') {
            srcp += 2; lex->langtype = (INode*)u64Type;
        } else if (strncmp(srcp, "size", 4)==0) {
            srcp += 4; lex->langtype = (INode*)usizeType;
        }
    }
    else
        // With no suffix a float takes the type of the place it is written into,
        // as an integer does (litAdoptNumberType), and is an f64 where nothing
        // says: unknownType here is newFLitNode's cue
        lex->langtype = unknownType;

    // A binary or octal literal that was reported is a plain integer, so nothing
    // after it reads a float or a value read from its spelling
    if (badRadix) {
        isFloat = '\0';
        intval = 0;
        overflow = '\0';
        lex->langtype = unknownType;
    }

    // Set value and type
    if (isFloat) {
        lex->val.floatlit = lexToFloat(srcbeg, srcp);
        lex->toktype = FloatLitToken;
        // A suffixed literal has its type from here and is generated at it, so a
        // value past its range was generated as infinity. Rounded as generation
        // rounds it, so a value just past f32's maximum that rounds down to it
        // still fits. An unsuffixed literal must fit f64 here; the f32 it may be
        // given is judged where it is given (litAdoptNumberType)
        int f32lit = lex->langtype == (INode*)f32Type;
        double value = lex->val.floatlit;
        if (isinf(value) || (f32lit && isinf((float)value)))
            errorMsgLex(ErrorFloatRange, f32lit
                ? "Float literal '%.*s' does not fit f32, the type its 'f' suffix gives it."
                : "Float literal '%.*s' does not fit f64.",
                (int)(srcp - srcbeg), srcbeg);
    }
    else {
        if (overflow)
            errorMsgLex(ErrorLitOverflow, "Integer literal '%.*s' does not fit in 64 bits", (int)(srcp - srcbeg), srcbeg);
        lex->val.uintlit = intval;
        lex->toktype = IntLitToken;
    }
    lex->srcp = srcp;
}

/** Tokenize an identifier or reserved token. Returns 0 when the word was
 * reported and dropped instead, with lex->srcp where scanning resumes: only a
 * '@' or '#' word that names nothing is. */
int lexScanIdent(char *srcp) {
    char *srcbeg = srcp;    // Pointer to the start of the token
    lex->tokp = srcbeg;
    srcp += utf8ByteSkip(srcp);  // Skip past already accepted first character
    while (1) {
        switch (*srcp) {

        // Allow digit, letter or underscore in token
        case '0': case '1': case '2': case '3': case '4':
        case '5': case '6': case '7': case '8': case '9':
        case 'a': case 'b': case 'c': case 'd': case 'e':
        case 'f': case 'g': case 'h': case 'i': case 'j':
        case 'k': case 'l': case 'm': case 'n': case 'o':
        case 'p': case 'q': case 'r': case 's': case 't':
        case 'u': case 'v': case 'w': case 'x': case 'y': case 'z':
        case 'A': case 'B': case 'C': case 'D': case 'E':
        case 'F': case 'G': case 'H': case 'I': case 'J':
        case 'K': case 'L': case 'M': case 'N': case 'O':
        case 'P': case 'Q': case 'R': case 'S': case 'T':
        case 'U': case 'V': case 'W': case 'X': case 'Y': case 'Z':
        case '_':
            srcp++;
            break;

        default:
            // Allow unicode letters in identifier name
            if (utf8IsLetter(srcp)) {
                srcp += utf8ByteSkip(srcp);
            }
            else {
                INode *identNode;
                // Find identifier token in name table and preserve info about it
                // Substitute token type when identifier is a keyword
                lex->val.ident = nametblFind(srcbeg, srcp-srcbeg);
                identNode = (INode*)lex->val.ident->node;
                if (identNode && identNode->tag == KeywordTag) {
                    lex->toktype = identNode->flags;
                    // A reserved word has no syntax to parse. Report it where it
                    // was written, then release the name so the rest of the
                    // compile treats it as the ordinary identifier the author
                    // meant. Releasing it also reports each reserved word once,
                    // at its first appearance, rather than at every use.
                    if (lex->toktype == ReservedToken) {
                        lex->srcp = srcp;
                        errorMsgLex(ErrorReserved,
                            "'%s' is reserved for a language feature that is not implemented yet. Rename it.",
                            &lex->val.ident->namestr);
                        lex->val.ident->node = NULL;
                        lex->toktype = IdentToken;
                        return 1;
                    }
                }
                else if (identNode && identNode->tag == PermTag)
                    lex->toktype = PermToken;
                // Every attribute is a keyword ('@opaque', '@unsized', '@c', ...),
                // so a '@' word that reaches here names none. It is reported
                // and dropped, and what follows it is read as though it were
                // absent. An attribute is an instruction about representation
                // or linkage that no code asks about; a fact other code may ask
                // about is a trait, which is what move-ness became [Jon 26 Sep].
                // ('@mustUse' asks only the compiler's diagnostics.)
                else if (*srcbeg == '@') {
                    if (strcmp(&lex->val.ident->namestr, "@samesize") == 0)
                        errorMsgLex(ErrorUnkAttr,
                            "'@samesize' is not an attribute: an enum is same-size by default, and '@unsized' declines it");
                    else if (strcmp(&lex->val.ident->namestr, "@move") == 0)
                        errorMsgLex(ErrorUnkAttr,
                            "'@move' is not an attribute: a type that moves declares the trait, 'struct Name is Move'");
                    else
                        errorMsgLex(ErrorUnkAttr, "'%s' is not a Cone attribute",
                            &lex->val.ident->namestr);
                    // The arguments written directly after the word, '(...)',
                    // belong to it: skip them as a unit so the parser does not
                    // meet a stray '(' and report a second error. Parentheses
                    // nest, and a string or character literal may hold either.
                    // An unclosed list is left alone for the parser to report.
                    if (*srcp == '(') {
                        char *p = srcp + 1;
                        uint32_t line = lex->linenbr;
                        char *linep = lex->linep;
                        int depth = 1;
                        while (*p && depth > 0) {
                            if (*p == '(') depth++;
                            else if (*p == ')') depth--;
                            else if (*p == '"' || *p == '\'') {
                                char q = *p++;
                                while (*p && *p != q && *p != '\n') {
                                    if (*p == '\\' && p[1] && p[1] != '\n')
                                        p++;
                                    p++;
                                }
                                if (*p != q)
                                    continue;
                            }
                            else if (*p == '\n') {
                                ++line;
                                linep = p + 1;
                            }
                            p++;
                        }
                        if (depth == 0) {
                            srcp = p;
                            lex->linenbr = line;
                            lex->linep = linep;
                        }
                    }
                    lex->srcp = srcp;
                    return 0;
                }
                // The '#' words the language means are keywords (keywordInit).
                // Any other is held for metaprogramming: reported and dropped
                // with the rest of its line, so that what is written after it
                // ('#each x in xs') is not reported as well. In a '#if'
                // condition only the word is dropped: the block that follows
                // the condition is on the same line, and a misspelt fact must
                // not take it along (parseHashIf reads the condition on and
                // refuses it quietly, for the word was refused here).
                else if (*srcbeg == '#') {
                    // A meta variable: one being declared, or one a declaration the parser is
                    // inside has made (parsemeta.c). The same word is reserved anywhere else
                    if (lexMetaDecl || parseMetaIsBound(lex->val.ident)) {
                        lex->toktype = MetaVarToken;
                        lex->srcp = srcp;
                        return 1;
                    }
                    errorMsgLex(ErrorReserved,
                        "'%s': '#' is reserved for metaprogramming, and only #if, #elif, #else, #each, #fields, #size, #align, #os, #arch, #debug, #defined, #define and #embed are built",
                        &lex->val.ident->namestr);
                    ++lexHashDropped;
                    if (!lexInHashCond)
                        while (*srcp && *srcp != '\n')
                            srcp++;
                    lex->srcp = srcp;
                    return 0;
                }
                else
                    lex->toktype = IdentToken;
                lex->srcp = srcp;
                return 1;
            }
        }
    }
}

/** Tokenize an identifier or reserved token */
void lexScanTickedIdent(char *srcp) {
    char *srcbeg = srcp++;    // Pointer to the start of the token
    lex->tokp = srcbeg;

    // Look for closing backtick, but not past the end of the line
    while (*srcp != '`' && *srcp && *srcp != '\n' && *srcp != '\r')
        srcp++;
    // Without one, the character after the backtick is taken as the name and
    // the next as the missing backtick, but neither is taken from past the
    // line's end or the source's: the name is what there is before it, and the
    // scan stays on it, so a line end is counted where any other is
    if (*srcp != '`') {
        errorMsgLex(ErrorBadTok, "Back-ticked identifier requires closing backtick");
        char *eol = srcp;
        char *namend = srcbeg + 2 < eol ? srcbeg + 2 : eol;
        lex->val.ident = nametblFind(srcbeg+1, namend - srcbeg - 1);
        lex->toktype = IdentToken;
        lex->srcp = namend < eol ? namend + 1 : eol;
        return;
    }

    // In a source the compiler generated, '`#n`' is the nth name it was given,
    // one no source can spell (Lexer.gennames)
    if (lex->gennames && srcbeg[1] == '#') {
        uint32_t n = 0;
        for (char *p = srcbeg + 2; p < srcp; ++p)
            n = n * 10 + (uint32_t)(*p - '0');
        if (n < lex->ngennames) {
            lex->val.ident = lex->gennames[n];
            lex->toktype = IdentToken;
            lex->srcp = srcp + 1;
            return;
        }
    }

    // Find identifier token in name table and preserve info about it
    lex->val.ident = nametblFind(srcbeg+1, srcp - srcbeg - 1);
    lex->toktype = IdentToken;
    lex->srcp = srcp + 1;
}

// Note a doc comment line the lexer has just passed: it lies from 'beg' to 'end', and
// began on line 'startline'. '///' (not '////') and '//!' lines are noted; every other
// comment is not. One that begins its line, or follows a line of its kind just above,
// is part of a run; a comment after code on its line (a trailing one) belongs to no run.
// A stretch lexed twice (a mark restored) notes nothing the second time.
static void lexNoteComment(char *beg, char *end, uint32_t startline) {
    CmtRuns *runs = lex->cmtruns;
    if (runs == NULL)
        return;
    char kind;
    if (beg[2] == '/' && beg[3] != '/')
        kind = 'D';
    else if (beg[2] == '!')
        kind = 'M';
    else
        return;
    CmtRun *last = runs->count ? &runs->items[runs->count - 1] : NULL;
    if (last && beg < last->end)
        return;
    for (char *p = lex->linep; p < beg; ++p)
        if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\x1a')
            return;
    if (last && last->kind == kind && startline == last->endline + 1) {
        last->end = end;
        last->endline = lex->linenbr;
        return;
    }
    if (runs->count == runs->avail) {
        runs->avail = runs->avail ? runs->avail * 2 : 16;
        CmtRun *grown = (CmtRun*)memAllocBlk(runs->avail * sizeof(CmtRun));
        if (runs->count)
            memcpy(grown, runs->items, runs->count * sizeof(CmtRun));
        runs->items = grown;
    }
    CmtRun *run = &runs->items[runs->count++];
    run->beg = beg;
    run->end = end;
    run->endline = lex->linenbr;
    run->kind = kind;
    run->used = 0;
}

int lexCmtRunAbove(Lexer *lexer, char *start, char **beg, char **end) {
    CmtRuns *runs = lexer->cmtruns;
    if (runs == NULL || runs->count == 0)
        return 0;
    // The last run that ends before 'start'
    uint32_t lo = 0, hi = runs->count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (runs->items[mid].end < start)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == 0)
        return 0;
    CmtRun *run = &runs->items[lo - 1];
    if (run->kind != 'D')
        return 0;
    // Only white space, and one line break, lies between the run and 'start'
    int newlines = 0;
    for (char *p = run->end; p < start; ++p) {
        if (*p == '\n')
            ++newlines;
        else if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\x1a')
            return 0;
    }
    if (newlines != 1)
        return 0;
    run->used = 1;
    *beg = run->beg;
    *end = run->end;
    return 1;
}

// The first top-level span of 'lexer''s file that is an item, not the 'mod' line
static char *lexFirstItem(Lexer *lexer, DclSpans *spans) {
    char *first = NULL;
    if (spans)
        for (uint32_t i = 0; i < spans->count; ++i) {
            DclSpan *span = spans->items[i];
            if (span->lexer == lexer && span->kind != SpanModLine && span->start
                && (first == NULL || span->start < first))
                first = span->start;
        }
    return first;
}

void lexDocCheck(Lexer *lexer, DclSpans *spans) {
    CmtRuns *runs = lexer->cmtruns;
    if (runs == NULL || lexer->genat)
        return;
    char *first = lexFirstItem(lexer, spans);
    for (uint32_t i = 0; i < runs->count; ++i) {
        CmtRun *run = &runs->items[i];
        if (run->kind == 'D' && !run->used) {
            run->used = 1;
            errorMsgPos(lexer, run->beg, WarnDocStray, "This '///' doc comment documents nothing: a declaration must follow it on the next line (only attributes may come between). Use '//' for a plain comment.");
        }
        else if (run->kind == 'M' && first && run->beg > first) {
            run->kind = 'X';
            errorMsgPos(lexer, run->beg, WarnDocStray, "This '//!' module doc comment comes after the module's first item: write it at the top of the file, before any item.");
        }
    }
}

// Skip over nested block comment. Every line inside it is counted, so the
// first diagnostic after the comment names the right line.
char *lexBlockComment(char *srcp) {
    int nest = 1;
    while (*srcp) {
        if (*srcp == '\n')
            srcp = lexNewLine(srcp);
        else if (*srcp == '*' && *(srcp + 1) == '/') {
            if (--nest == 0)
                return srcp+2;
            ++srcp; ++srcp;
        }
        else if (*srcp == '/' && *(srcp + 1) == '*') {
            ++nest;
            ++srcp; ++srcp;
        }
        // ignore tokens inside line comment
        else if (*srcp == '/' && *(srcp + 1) == '/') {
            srcp += 2;
            while (*srcp && *srcp != '\n')
                ++srcp;
        }
        // ignore tokens inside string literal
        else if (*srcp == '"') {
            ++srcp;
            while (*srcp && *srcp != '"') {
                if (*srcp == '\n')
                    srcp = lexNewLine(srcp);
                else if (*srcp == '\\' && *(srcp + 1))
                    srcp += 2;
                else
                    ++srcp;
            }
            if (*srcp)
                ++srcp;
        }
        else
            ++srcp;
    }
    return srcp;
}

// A line mark, where a generated include file has one at srcp (LexLineMark):
// the line after it is line <n> of <file>, the package's source the text after
// it was copied from. A block of its own takes over from the current one there,
// the same text under the source's name and numbered from <n>, so that a node
// built after the mark reports the source's file and line, and one built before
// it keeps its own. Anything else is the comment it looks like
static void lexLineMark(char *srcp) {
    size_t marklen = strlen(LexLineMark);
    if (strncmp(srcp, LexLineMark, marklen) != 0)
        return;
    char *p = srcp + marklen;
    uint32_t line = 0;
    while (*p >= '0' && *p <= '9')
        line = line * 10 + (*p++ - '0');
    if (line == 0 || *p++ != ' ' || *p++ != '"')
        return;
    char *name = p;
    while (*p && *p != '"' && *p != '\n')
        ++p;
    if (*p != '"' || p == name)
        return;
    Lexer *marked = (Lexer*)memAllocBlk(sizeof(Lexer));
    *marked = *lex;
    marked->url = memAllocStr(name, p - name);
    // The mark's own line end counts the line after it
    marked->linenbr = line - 1;
    if (marked->prev)
        marked->prev->next = marked;
    lex = marked;
}

// Shortcut macro for return a punctuation token
#define lexReturnPuncTok(tok, skip) { \
    lex->toktype = tok; \
    lex->tokp = srcp; \
    lex->srcp = srcp + (skip); \
    return; \
}

// Decode next token from the source into new lex->token
void lexNextTokenx() {
    char *srcp;
    srcp = lex->srcp;
    lex->prevend = srcp;
    lex->prevlinep = lex->linep;
    lex->prevlinenbr = lex->linenbr;
    while (1) {
        switch (*srcp) {

        // Numeric literal (integer or float)
        case '0': case '1': case '2': case '3': case '4':
        case '5': case '6': case '7': case '8': case '9':
            lexScanNumber(srcp);
            return;

        // ' ' - single character surrounded with single quotes
        case '\'':
            lexScanChar(srcp);
            return;

        // " " - string surrounded with double quotes
        case '"':
            lexScanString(srcp);
            return;

        // $" " - an interpolated string; a '$' not before a quote is no token
        case '$':
            if (srcp[1] == '"') {
                lexScanStr(srcp, 1, 0, '"', 1);
                return;
            }
            lex->tokp = srcp;
            errorMsgLex(ErrorBadTok, "Bad character '$' starting unknown token: an interpolated string is $\"...\", the quote directly after the '$'");
            srcp++;
            break;

        // Identifier
        case 'a': case 'b': case 'c': case 'd': case 'e':
        case 'f': case 'g': case 'h': case 'i': case 'j':
        case 'k': case 'l': case 'm': case 'n': case 'o':
        case 'p': case 'q': case 'r': case 's': case 't':
        case 'u': case 'v': case 'w': case 'x': case 'y': case 'z':
        case 'A': case 'B': case 'C': case 'D': case 'E':
        case 'F': case 'G': case 'H': case 'I': case 'J':
        case 'K': case 'L': case 'M': case 'N': case 'O':
        case 'P': case 'Q': case 'R': case 'S': case 'T':
        case 'U': case 'V': case 'W': case 'X': case 'Y': case 'Z':
        case '_':
            // r"..." and r"""...""" are raw string literals, r`...` the one that may
            // hold double quotes: an 'r' directly before a quote or a backtick opens
            // one, and is no identifier
            if (*srcp == 'r' && srcp[1] == '"') {
                lexScanStr(srcp, 0, 1, '"', srcp[2] == '"' && srcp[3] == '"' ? 3 : 1);
                return;
            }
            if (*srcp == 'r' && srcp[1] == '`') {
                lexScanStr(srcp, 0, 1, '`', 1);
                return;
            }
            lexScanIdent(srcp);
            return;

        // An attribute; or a '@' or '#' word naming nothing, reported and skipped
        case '#': case '@':
            if (lexScanIdent(srcp))
                return;
            srcp = lex->srcp;
            break;

        // backtick enclosed identifiers
        case '`':
            lexScanTickedIdent(srcp);
            return;

        // A range operator is '..<' or '..='; a bare '..' is lexed to be refused
        // between a start and an end (it ends an open range too, 's[a..]'), and
        // '...' to be refused. An integer literal already stops at '..', so
        // '0..=3' is a range and not a float.
        case '.':
            if (*(srcp + 1) == '.') {
                if (*(srcp + 2) == '.')
                    lexReturnPuncTok(EllipsisToken, 3);
                if (*(srcp + 2) == '<')
                    lexReturnPuncTok(DotDotLessToken, 3);
                if (*(srcp + 2) == '=')
                    lexReturnPuncTok(DotDotEqToken, 3);
                lexReturnPuncTok(DotDotToken, 2);
            }
            lexReturnPuncTok(DotToken, 1);
        case ',': lexReturnPuncTok(CommaToken, 1);
        case '~': lexReturnPuncTok(TildeToken, 1);

        case '+': 
            if (*(srcp + 1) == '=') {
                lexReturnPuncTok(PlusEqToken, 2);
            }
            else if (*(srcp + 1) == '+') {
                lexReturnPuncTok(IncrToken, 2);
            }
            else if (*(srcp + 1) == '[' && *(srcp + 2) == ']') {
                lexReturnPuncTok(PlusArrayRefToken, 3);
            }
            else if (*(srcp + 1) == '<') {
                lexReturnPuncTok(PlusVirtRefToken, 2);
            }
            else {
                lexReturnPuncTok(PlusToken, 1);
            }

        case '-': 
            if (*(srcp + 1) == '=') {
                lexReturnPuncTok(MinusEqToken, 2);
            }
            else if (*(srcp + 1) == '-') {
                lexReturnPuncTok(DecrToken, 2);
            }
            else {
                lexReturnPuncTok(DashToken, 1);
            }

        case '*': 
            if (*(srcp + 1) == '=') {
                lexReturnPuncTok(MultEqToken, 2);
            }
            else {
                lexReturnPuncTok(StarToken, 1);
            }

        case '%': 
            if (*(srcp + 1) == '=') {
                lexReturnPuncTok(RemEqToken, 2);
            }
            else {
                lexReturnPuncTok(PercentToken, 1);
            }

        case '^': 
            if (*(srcp + 1) == '=') {
                lexReturnPuncTok(XorEqToken, 2);
            }
            else {
                lexReturnPuncTok(CaretToken, 1);
            }

        case '&': 
            if (*(srcp + 1) == '=') {
                lexReturnPuncTok(AndEqToken, 2);
            }
            else if (*(srcp + 1) == '[' && *(srcp + 2) == ']') {
                lexReturnPuncTok(ArrayRefToken, 3);
            }
            else if (*(srcp + 1) == '<') {
                lexReturnPuncTok(VirtRefToken, 2);
            }
            else {
                lexReturnPuncTok(AmperToken, 1);
            }

        // '|', '|=' and '||'
        case '|':
            if (*(srcp + 1) == '=') {
                lexReturnPuncTok(OrEqToken, 2);
            }
            else if (*(srcp + 1) == '|') {
                lexReturnPuncTok(OrOrToken, 2);
            }
            else {
                lexReturnPuncTok(BarToken, 1);
            }

        // '=', '==' and '==='
        case '=':
            if (*(srcp + 1) == '=')    {
                if (*(srcp + 2) == '=') {
                    lexReturnPuncTok(SameToken, 3);
                }
                else {
                    lexReturnPuncTok(EqToken, 2);
                }
            }
            else if (*(srcp + 1) == '>') {
                lexReturnPuncTok(FatArrowToken, 2);
            }
            else {
                lexReturnPuncTok(AssgnToken, 1);
            }

        // '!', '!=' and '!=='
        case '!':
            if (*(srcp + 1) == '=') {
                if (*(srcp + 2) == '=') {
                    lexReturnPuncTok(NotSameToken, 3);
                }
                else {
                    lexReturnPuncTok(NeToken, 2);
                }
            }
            else {
                lexReturnPuncTok(NotToken, 1);
            }

        // '<', '<=', '<=>' (three-way comparison), '<-' (send) and '<->' (swap)
        case '<':
            if (*(srcp + 1) == '-') {
                if (*(srcp + 2) == '>') {
                    lexReturnPuncTok(SwapToken, 3);
                }
                else {
                    lexReturnPuncTok(LessDashToken, 2);
                }
            }
            else if (*(srcp + 1) == '=') {
                if (*(srcp + 2) == '>') {
                    lexReturnPuncTok(ThreeWayToken, 3);
                }
                else {
                    lexReturnPuncTok(LeToken, 2);
                }
            }
            else if (*(srcp + 1) == '<') {
                if (*(srcp + 2) == '=') {
                    lexReturnPuncTok(ShlEqToken, 3);
                }
                else {
                    lexReturnPuncTok(ShlToken, 2);
                }
            }
            else {
                lexReturnPuncTok(LtToken, 1);
            }

        // '>' and '>='
        case '>':
            if (*(srcp + 1) == '=') {
                lexReturnPuncTok(GeToken, 2);
            }
            else if (*(srcp + 1) == '>') {
                if (*(srcp + 2) == '=') {
                    lexReturnPuncTok(ShrEqToken, 3);
                }
                else {
                    lexReturnPuncTok(ShrToken, 2);
                }
            }
            else {
                lexReturnPuncTok(GtToken, 1);
            }

        // '?.' is held (syntax-lexical.html#held): a member of what '?' gives is
        // reached as '(a?).b'. It is reported and read as '.', so the member it
        // reaches is parsed as it was meant.
        case '?':
            if (*(srcp + 1) == '.') {
                lex->tokp = srcp;
                errorMsgLex(ErrorReserved,
                    "'?.' is reserved. To reach a member of what '?' gives, write '(a?).b'");
                lexReturnPuncTok(DotToken, 2);
            }
            else
                lexReturnPuncTok(QuesToken, 1);
        case '[': 
            lexReturnPuncTok(LBracketToken, 1);
        case ']': 
            lexReturnPuncTok(RBracketToken, 1);
        case '(': 
            lexReturnPuncTok(LParenToken, 1);
        case ')': 
            lexReturnPuncTok(RParenToken, 1);

        // ':' and ':='
        case ':':
            if (*(srcp + 1) == '=') {
                lexReturnPuncTok(LAssgnToken, 2);
            }
            else {
                lexReturnPuncTok(ColonToken, 1);
            }

        // ';'
        case ';':
            lexReturnPuncTok(SemiToken, 1);

        case '{': 
            lexReturnPuncTok(LCurlyToken, 1);
        case '}': 
            lexReturnPuncTok(RCurlyToken, 1);
        
        // '/' or '//' or '/*'
        case '/':
            // Line comment: '//'. One opening a line of a generated include
            // file may be a line mark
            if (*(srcp+1)=='/') {
                char *cmtbeg = srcp;
                int linemark = 0;
                if ((lex->flags & LexLineMarks) && srcp == lex->linep) {
                    lexLineMark(srcp);
                    linemark = strncmp(srcp, LexLineMark, strlen(LexLineMark)) == 0;
                }
                srcp += 2;
                while (*srcp && *srcp!='\n')
                    srcp++;
                if (!linemark)
                    lexNoteComment(cmtbeg, srcp, lex->linenbr);
            }
            // Block comment, nested: '/*'
            else if (*(srcp + 1) == '*') {
                char *cmtbeg = srcp;
                uint32_t cmtline = lex->linenbr;
                srcp = lexBlockComment(srcp+2);
                lexNoteComment(cmtbeg, srcp, cmtline);
            }
            // '/' operator (e.g., division)
            else if (*(srcp + 1) == '=') {
                lexReturnPuncTok(DivEqToken, 2);
            }
            else
                lexReturnPuncTok(SlashToken, 1);
            break;

        // Ignore white space. U+001A (Ctrl-Z, the old DOS end-of-file mark) is
        // white space like the space and the tab, not an end of the source:
        // only NUL ends one. So a file ending in a Ctrl-Z still compiles, and
        // code after one is read as code
        case ' ': case '\t': case '\x1a':
            srcp++;
            break;

        // Ignore carriage return
        case '\r':
            srcp++;
            break;

        // Handle new line
        case '\n':
            srcp = lexNewLine(srcp);
            break;

        // End-of-file
        case '\0':
            lexReturnPuncTok(EofToken, 0);

        // Bad character
        default:
            {
                if (utf8IsLetter(srcp)) {
                    // Treat unicode character as the start of an identifier
                    lexScanIdent(srcp);
                    return;
                }
                else {
                    lex->tokp = srcp;
                    errorMsgLex(ErrorBadTok, "Bad character '%.*s' starting unknown token", utf8ByteSkip(srcp), srcp);
                    srcp += utf8ByteSkip(srcp);
                }
            }
        }
    }
}

// Obtain next token (and time how long it takes)
void lexNextToken() {
    timerBegin(LexTimer);
    lexNextTokenx();
    lexMetaDecl = 0;
    timerBegin(ParseTimer);
}

int lexNextIsHash() {
    char *srcp = lex->srcp;
    while (*srcp == ' ' || *srcp == '\t' || *srcp == '\r' || *srcp == '\n' || *srcp == '\x1a')
        srcp++;
    return *srcp == '#';
}

void lexMarkSave(LexMark *mark) {
    memcpy(mark->val, &lex->val, sizeof(mark->val));
    mark->strlen = lex->strlen;
    mark->langtype = lex->langtype;
    mark->srcp = lex->srcp;
    mark->tokp = lex->tokp;
    mark->linep = lex->linep;
    mark->prevend = lex->prevend;
    mark->prevlinep = lex->prevlinep;
    mark->linenbr = lex->linenbr;
    mark->prevlinenbr = lex->prevlinenbr;
    mark->toktype = lex->toktype;
}

void lexMarkRestore(LexMark *mark) {
    memcpy(&lex->val, mark->val, sizeof(mark->val));
    lex->strlen = mark->strlen;
    lex->langtype = mark->langtype;
    lex->srcp = mark->srcp;
    lex->tokp = mark->tokp;
    lex->linep = mark->linep;
    lex->prevend = mark->prevend;
    lex->prevlinep = mark->prevlinep;
    lex->linenbr = mark->linenbr;
    lex->prevlinenbr = mark->prevlinenbr;
    lex->toktype = mark->toktype;
}

// Is the token after the current one the keyword 'word'? A look at the source
// text and nothing more: no token is lexed, so nothing is reported twice and the
// lexer stays where it was. Only white space may come between; a comment there
// hides the keyword. The grammar needs this in one place -- a 'pub' after a
// declaration, which is a fold clause's 'pub use' or else the start of the next
// statement after a missing ';' -- and one keyword is all it ever looks for.

// Whether the text at srcp is the keyword 'word'. The word must end where the
// keyword does, not run on into a longer name
static int lexIsWordAt(char *srcp, char *word) {
    size_t len = strlen(word);
    if (strncmp(srcp, word, len) != 0)
        return 0;
    char after = srcp[len];
    return !(isalnum((unsigned char)after) || after == '_' || (after & 0x80));
}

int lexNextIsWord(char *word) {
    char *srcp = lex->srcp;
    while (*srcp == ' ' || *srcp == '\t' || *srcp == '\r' || *srcp == '\n' || *srcp == '\x1a')
        srcp++;
    return lexIsWordAt(srcp, word);
}

int lexIsAmpAmp() {
    return lex->toktype == AmperToken && *lex->srcp == '&';
}

// Pass over the white space and comments in front of a token, on text that is
// not a block: nothing is counted, since there is no block to count it in
static char *lexSkipTrivia(char *srcp) {
    while (1) {
        if (*srcp == ' ' || *srcp == '\t' || *srcp == '\r' || *srcp == '\n' || *srcp == '\x1a')
            srcp++;
        else if (*srcp == '/' && srcp[1] == '/') {
            while (*srcp && *srcp != '\n')
                srcp++;
        }
        else if (*srcp == '/' && srcp[1] == '*') {
            // Nested, and blind to what is inside a line comment or a string,
            // as lexBlockComment is
            int nest = 1;
            srcp += 2;
            while (*srcp && nest > 0) {
                if (*srcp == '*' && srcp[1] == '/') {
                    --nest;
                    srcp += 2;
                }
                else if (*srcp == '/' && srcp[1] == '*') {
                    ++nest;
                    srcp += 2;
                }
                else if (*srcp == '/' && srcp[1] == '/') {
                    while (*srcp && *srcp != '\n')
                        ++srcp;
                }
                else if (*srcp == '"') {
                    ++srcp;
                    while (*srcp && *srcp != '"')
                        srcp += (*srcp == '\\' && srcp[1]) ? 2 : 1;
                    if (*srcp)
                        ++srcp;
                }
                else
                    ++srcp;
            }
        }
        else
            return srcp;
    }
}

int lexInterpEndsEntry() {
    char *srcp = lexSkipTrivia(lex->srcp);
    return *srcp == ',' || *srcp == ';' || *srcp == ')' || *srcp == '}' || *srcp == '\0';
}

// With the lexer on a name, does what follows it begin a value rather than
// continue an expression the name begins? Asked of 'fill' at the start of an
// entry after '<-', which is the contextual word when space and then a value
// follow it ('xs <- fill 0', 'fill -1', 'fill (a, b)', 'fill Point(1, 2)')
// and the name otherwise ('xs <- fill;', 'fill(1)', 'fill[0]', 'fill.len()',
// 'fill + 1', 'fill of 3'). After the space, a token that can do either --
// '-', '*', '&', '(' and '[' -- is taken as beginning the value, so a variable
// named 'fill' used in an expression there is written without the space or
// parenthesized: 'fill-1', '(fill - 1)'. Read off the text as lexNextIsWord is.
int lexNextOpensValue() {
    char *srcp = lex->srcp;
    if (!(*srcp == ' ' || *srcp == '\t' || *srcp == '\r' || *srcp == '\n' || *srcp == '/'))
        return 0;
    srcp = lexSkipTrivia(srcp);
    char c = *srcp;
    if (isalpha((unsigned char)c) || c == '_' || (c & 0x80)) {
        // A name opens a value, unless it is a word that continues an expression
        static char *infix[] = {"as", "into", "is", "of", NULL};
        for (char **word = infix; *word; ++word) {
            if (lexIsWordAt(srcp, *word))
                return 0;
        }
        return 1;
    }
    switch (c) {
    case '-': case '+': case '*': case '&':
        // '-=', '+=', '*=', '&=', '++' and '--' continue the name
        return srcp[1] != '=' && srcp[1] != c;
    case '(': case '[': case '{': case '"': case '\'': case '`': case '~': case '?':
        return 1;
    default:
        return isdigit((unsigned char)c) != 0;
    }
}

// With the lexer on the 'each' that begins an entry after '<-', does the entry
// give loop variables, 'each x in src' and 'each k, v in pairs', rather than
// just a source, 'each src'? It does when what follows is names separated by
// commas and then 'in'. Read off the text as lexNextIsWord is.
int lexEachHasVars() {
    char *srcp = lexSkipTrivia(lex->srcp);
    while (1) {
        if (!(isalpha((unsigned char)*srcp) || *srcp == '_' || (*srcp & 0x80)))
            return 0;
        while (isalnum((unsigned char)*srcp) || *srcp == '_' || (*srcp & 0x80))
            ++srcp;
        srcp = lexSkipTrivia(srcp);
        if (lexIsWordAt(srcp, "in"))
            return 1;
        if (*srcp != ',')
            return 0;
        srcp = lexSkipTrivia(srcp + 1);
    }
}

// With the lexer on a name in a function-reference type's parameter list, is
// the name the start of a type -- a parameter written as its type alone -- rather
// than a parameter's own name? It is when what follows could not begin a
// parameter's type: a '.' (a path to a type, 'geomath.Vec3'), or a '[' opening
// type arguments ('List[i32]', 'Array[i32, 4]'), told apart from a parameter
// named before the old array type's brackets ('xs [4; i32]', which name
// resolution refuses as a type) by the ';' those brackets hold at their own
// level. Read off the text as
// lexNextIsWord is, so nothing is lexed twice.
int lexPeekIsLifetime() {
    char *srcp = lexSkipTrivia(lex->srcp);
    if (srcp[0] == '\'' && srcp[1] == '=' && isalpha(srcp[2]))
        return 1;
    return srcp[0] == '\'' && isalpha(srcp[1]) && srcp[2] != '\'';
}

// With the lexer on a token, does the next one begin a name?
int lexPeekIsIdent() {
    char *srcp = lexSkipTrivia(lex->srcp);
    return isalpha((unsigned char)srcp[0]) || srcp[0] == '_';
}

// With the lexer on a token, is the next one '{'?
int lexPeekIsCurly() {
    return *lexSkipTrivia(lex->srcp) == '{';
}

// With the lexer on a 'let' or 'var' that begins a local, does what follows begin a pattern that
// binds, rather than a declaration of a name? It does when a reference mark begins it ('&mut Err(e)')
// or a name on the same line is followed by '(', '.' or '[' ('Some(n)', 'Shape.Circle(c)',
// 'Option[i32](n)'), none of which a declared name may be followed by. Read off the text as
// lexNextIsWord is.
int lexNextOpensPattern() {
    char *srcp = lex->srcp;
    while (*srcp == ' ' || *srcp == '\t')
        srcp++;
    if (*srcp == '&' || *srcp == '*' || *srcp == '+')
        return 1;
    if (!(isalpha((unsigned char)*srcp) || *srcp == '_' || (*srcp & 0x80)))
        return 0;
    while (isalnum((unsigned char)*srcp) || *srcp == '_' || (*srcp & 0x80))
        ++srcp;
    while (*srcp == ' ' || *srcp == '\t')
        srcp++;
    if (*srcp == '(' || *srcp == '.')
        return 1;
    // Type arguments, 'Option[i32](n)': the brackets are followed by the binding's parentheses or by
    // a path's next name. A name and the brackets of an array type, 'xs [4; i32]', are no pattern.
    if (*srcp != '[')
        return 0;
    int depth = 0;
    for (; *srcp && *srcp != '\n'; ++srcp) {
        if (*srcp == '[')
            ++depth;
        else if (*srcp == ']' && --depth == 0) {
            ++srcp;
            break;
        }
    }
    return depth == 0 && (*srcp == '(' || *srcp == '.');
}

int lexStatementHasElse() {
    int depth = 0;
    for (char *srcp = lex->tokp; *srcp; ++srcp) {
        char c = *srcp;
        if (c == '(' || c == '[' || c == '{')
            ++depth;
        else if (c == ')' || c == ']' || c == '}') {
            if (--depth < 0)
                return 0;
        }
        else if (c == ';' && depth == 0)
            return 0;
        else if (c == 'e' && depth == 0 && strncmp(srcp, "else", 4) == 0
            && (srcp == lex->tokp || !(isalnum((unsigned char)srcp[-1]) || srcp[-1] == '_' || srcp[-1] == '#'))
            && !(isalnum((unsigned char)srcp[4]) || srcp[4] == '_'))
            return 1;
    }
    return 0;
}

int lexIdentOpensType() {
    char *srcp = lexSkipTrivia(lex->srcp);
    return *srcp == '.' || *srcp == '[';
}

// Does this source's first statement begin 'mod' or 'pub mod'? The folder sweep
// asks it of every file it finds before any file is parsed, because the answer
// decides which module the file is: one that opens with a 'mod' declaration is a
// module of its own. It is read off the text, so nothing is lexed twice and
// nothing about the file's first tokens is reported ahead of its parse.
// 'mod trait' is not a module declaration but a declaration of a module trait,
// which a file of the folder's module may open with like any other
int lexOpensWithMod(char *src) {
    char *srcp = lexSkipTrivia(src);
    if (lexIsWordAt(srcp, "pub"))
        srcp = lexSkipTrivia(srcp + 3);
    if (!lexIsWordAt(srcp, "mod"))
        return 0;
    return !lexIsWordAt(lexSkipTrivia(srcp + 3), "trait");
}
