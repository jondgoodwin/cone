/** Parser
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef parser_h
#define parser_h

#include "../ir/ir.h"
typedef struct ConeOptions ConeOptions;

// A BUILD DESCRIPTION is what Congo hands the compiler: which files make up
// each module of one package, where each module's imports are, and what to
// produce (parsebuild.c). These are its entries, read before anything is parsed.

// 'import name: "path"': where a described module's 'import name' is found; or,
// written at the top level, a PACKAGE LINE, where an include file's is found
typedef struct BuildImport {
    Name *name;
    char *path;             // Canonical; a relative path is relative to the description's folder
} BuildImport;

// 'name: { ... }': one module of the package, its files and its child modules
typedef struct BuildModule {
    Name *name;
    char **files;           // Canonical paths, in the order written; the first may declare the module
    struct BuildModule **children;
    BuildImport *imports;
    uint32_t nfiles, nchildren, nimports;
    uint32_t availfiles, availchildren, availimports;
    int isimport;           // Stands for the file an import line names, whose name is the import's,
                            // and whose imports are the description's package lines
} BuildModule;

typedef struct BuildDesc {
    BuildModule *root;      // The package's module
    BuildModule *packages;  // The package lines, as the import lines of an entry standing for no module
    int library;            // 'output: library': the root is named, and prefixes every symbol
} BuildDesc;

// A generator's signature as parseFnSig read it, 'fn walk(t &Tree) yields &Node':
// where its parameter list and the type after 'yields' are written, which the
// declarations it stands for are generated from (parsegen.c)
typedef struct GenSig {
    char *parms, *parmsend;     // The parameter list: its '(' to just past its ')'
    char *ytype, *ytypeend;     // The type after 'yields'
    char *etype, *etypeend;     // The type after 'ends', the value the generator ends with; NULL where it ends with none
    char *tparms, *tparmsend;   // The function's own type parameters, between its '[' and ']'; NULL where none
    Nodes *tnames;              // Their names (GenVarDclNode)
    Name *stepname;             // A two-way generator's step parameter, 'yields fn(x: T) Y'; NULL for a one-way one
    char *steptype, *steptypeend;   // and its type, as written
    int isasync;                // 'async fn ... yields': an async generator
} GenSig;

// The generator whose body is being read: the names of the functions that make
// its results, which a 'yield' and a 'return' in the body call (parsegen.c)
typedef struct GenCtx {
    Name *some;             // Makes 'Some(value)', what a 'yield' hands the caller
    Name *none;             // Makes 'None', what the body's end and a 'return' hand it
    Name *name;             // The generator's own name, for a message
    Name *recv;             // A method's receiver as the generator holds it, which 'self' in its body names; else NULL
    INsTypeNode *type;      // The type whose method it is, which 'Self' in its body names; else NULL
    int yields;             // How many 'yield's the body holds so far
    Name *stepname;         // A two-way generator's step parameter as the body names it, else NULL
    Name *stepin;           // and the name of 'next''s parameter that carries each input into it
    char *ytype, *ytypeend; // A 'yields' closure's, which has no 'some' or 'none' of its own: the type after 'yields', as written
    // A generator that ends with a value ('ends E'): 'return v' hands the caller
    // 'Ended(v)', made by 'end' (a closure's from 'etype', as written)
    int ends;
    Name *end;
    char *etype, *etypeend;
} GenCtx;

// Where a field's or a parameter's type and default value are written, which
// an 'actor' copies into the declarations it generates (parseactor.c)
typedef struct DclText {
    INode *dcl;             // The field or parameter
    char *type, *typeend;   // Its type as written; NULL where none is
    char *value, *valueend; // Its default value, after the '='; NULL where none is
} DclText;

typedef struct DclTexts {
    DclText *items;
    uint32_t count, avail;
    uint32_t awaits;        // How many 'await's the actor's body holds so far
    Nodes *awaiting;        // Each function of the body whose own body holds an 'await' (parseFn)
    uint32_t selfactors;    // How many times the actor's body writes 'selfactor'
    Nodes *behaviours;      // Each function of the body declared 'async fn', a behaviour (parseStruct)
    char *tparms, *tparmsend; // Where the declaration's type parameters are written, between its brackets; NULL where it has none (parseStruct)
    char *istext, *isend;   // Where its 'is' list is written, after the 'is'; NULL where it has none (parseStruct)
    uint32_t isnames;       // How many abstractions the list names
} DclTexts;

typedef struct ParseState {
    ProgramNode *pgm;       // Program node
    ModuleNode *mod;        // Current module
    INsTypeNode *typenode;  // Current type
    int inrettype;          // Non-zero while parseFnSig reads a return type, where a '{' opens the declared function's body
    int inlist;             // Non-zero inside a parenthesised or bracketed list, where a comma continues the list, so a
                            // function signature read there ends its return type before it (parseFnSig)
    int intype;             // Non-zero while parseType reads a type, where '&new' is a permission, not a borrow of a construction
    FnSigNode *lifesig;     // The signature whose types are being read, where a type may name lifetimes ('&'a T', 'Cursor['a]'); NULL elsewhere
    StructNode *lifestruct; // The struct (or enum) whose field's type is being read, which may name its lifetimes; NULL elsewhere
    int entryparen;         // Non-zero while an entry after '<-' is begun: a '(' first is a parenthesized list of entries (parseEntry)
    ModuleNode *core;       // The core package, once loaded: every module loaded after it imports it
    BuildModule *build;     // The build description's entry for the current module; NULL where it is not described
    int generated;          // The file being parsed is a generated include file, which alone may
                            // hold a nested module block, 'mod sub { ... }' (parseModuleBlock)
    Nodes *blockmods;       // Where a nested block's module goes instead of the program's modules:
                            // the generator's self-check, which parses beside the program

    // Where the declaration parseFn or parseVarDcl last read has its body or
    // value, for the span its caller records (dclspan.h). Each is written as the
    // function returns, so a function nested in a body does not disturb it
    char *bodyp;            // A function's '{', a variable's '='; NULL where it has none
    char *bodyendp;         // Just past that body or value
    char *nameendp;         // A variable: just past its name
    int typed;              // A variable: its type is written
    char *typep;            // A variable: where its type is written, and just past it; NULL where none is
    char *typeendp;
    int usingdcl;           // A variable: parseVarDcl read it as bound by a 'using' pattern (its type is the Some it takes the payload of, its value the call)
    // Where a struct's header ends and where its 'is' list does, for the span
    // of the struct just parsed (dclspan.h); written as parseStruct returns
    char *hdrendp;
    char *isendp;

    // Non-zero while the items of an 'extern trust' block, or the body of a
    // 'struct ... trust', are read: an 'extern' declared there is vouched for
    int vouching;

    // While an actor's body is read, where each field's and parameter's type
    // and default value are written (parseFieldDclBody, parseFnSig); else NULL
    DclTexts *dcltexts;

    // A generator (parsegen.c). parseFnSig writes 'isgen' and 'gensig' as it
    // returns, for the parseFn that called it; 'genctx' is the generator whose
    // body is being read, NULL elsewhere (a function nested in the body is no
    // generator)
    int isgen;
    GenSig gensig;
    GenCtx *genctx;
    int asyncgen;           // 'async' was read before the 'fn' about to be parsed: an async generator
    int library;           // The package is being compiled as a library, whose include file declares what it exports
    int genoperand;         // How many 'if', 'match', loop or block terms enclose what is being read: expression operands
    int awaitoperand;       // Non-zero as the operand of 'await' is begun: its suffixes stop before a '?', which
                            // applies to what the wait gives, 'await x?' being '(await x)?' (parsePrefix)
    int trydepth;           // How many 'try' blocks of the body being read enclose what is read: a '?' there leaves
                            // the innermost, not the function (parseTry). A function or closure in one starts at none
    // The struct being read: where its type parameters are written, between its
    // '[' and ']', which a generator method copies (parsegen.c); NULL where none
    char *tparms, *tparmsend;
    // Non-zero while the walk written for a 'yield each' with no 'else' is read: its
    // patterns are marked with it (NameUseNode's 'yieldeach', YieldEachDrops or Keeps)
    uint8_t yieldeach;
    // The names the function being read declared so far (parameters, 'let's, arm
    // bindings), nested functions' included until each ends. An '&fn' literal
    // takes a copy, to tell its reader that a name it cannot see is one of these
    Name **locnames;
    uint32_t loccnt, loccap;
} ParseState;

// Record where a field's or a parameter's type and value are written, when an
// actor's body is being read
void parseDclText(ParseState *parse, INode *dcl, char *type, char *typeend, char *value, char *valueend);

// actor: 'actor Name { ... }', with the lexer on 'actor' (parseactor.c)
// Returns the handle struct, or NULL where the declaration was refused before
// one was made, and gives 'spans' the spans of the braces as written
INode *parseActor(ParseState *parse, uint16_t pubflag, DclSpans **spans);

// With the lexer on 'async': read 'async fn' up to the 'fn', which parseFn
// then reads. Where 'async' stands without 'fn', or 'where' is not an actor's
// body ('where' names what is being declared into, NULL in an actor's), it is
// reported and the declaration passed over. Returns whether parseFn should
// read one (parseactor.c)
int parseBehaviourWords(char *where);
// With the lexer on 'async': is it an async generator's header?
int parseAsyncGenAhead();
// The actors package, bound under 'bound' for an async generator's module
int parseActorForGenerator(ParseState *parse, INode *at, Name *bound);

// parsegen.c: generators, 'fn walk(t: &Tree) yields &Node { ... yield n; ... }'
//
// Called by parseFn, a generator's signature read: its body is read with the
// generator's context set (parseGenBegin), and then parseGenFinish makes the
// declarations the generator stands for, returning the one that takes its name,
// the function that makes the generator, in place of the one parseFn read
GenCtx *parseGenBegin(ParseState *parse, FnDclNode *fn, GenSig *sig);
FnDclNode *parseGenFinish(ParseState *parse, FnDclNode *fn, GenSig *sig, GenCtx *ctx, BlockNode *body);
// Does a type declare an invariant lifetime, which a generator method of it cannot yet hold?
int parseGenTypeInvariant(StructNode *type);
// In a generator's body, 'self' is its method's receiver and 'Self' the type it is a method of,
// where the generator is a struct of its own: the name use as it is to be read (parsegen.c)
INode *parseGenName(ParseState *parse, NameUseNode *use);
// A 'yield' statement, with the lexer on 'yield': 'yield e;' or 'yield each src;'
INode *parseYield(ParseState *parse);
// The call giving a generator's 'None', which its 'return' and the end of its body hand the caller
INode *parseGenNone(ParseState *parse);
// The call giving 'Ended(value)', what 'return value' hands the caller of a generator that ends with one
INode *parseGenEndValue(ParseState *parse, INode *value);
// A loop's 'else', or, of an 'each', 'else let end'; NULL where there is none (parsefnflow.c)
BlockNode *parseLoopElse(ParseState *parse, int isEach);
// The step of a two-way generator, 'fn(x: T)' after 'yields', with the lexer on 'fn' (parsetype.c)
void parseGenStepParm(ParseState *parse, GenSig *gensig);
// A closure written 'fn () [..] yields T { .. }', an inline generator (closure.h): the
// context its body is read in, and then, the body read, the declarations its type check
// makes its struct from, made from text and kept on the literal
GenCtx *parseGenClosureBegin(ParseState *parse, GenSig *sig);
struct ClosureGen *parseGenClosureFinish(ParseState *parse, ClosureNode *clo, GenSig *sig, GenCtx *ctx, BlockNode *body, int isasync);

// When parsing a variable definition, what syntax is allowed?
enum ParseFlags {
    ParseMayName = 0x8000,        // The variable may be named
    ParseMayAnon = 0x4000,        // The variable may be anonymous
    ParseMaySig  = 0x2000,        // The variable may be signature only
    ParseMayImpl = 0x1000,        // The variable may implement a code block
    ParseEmbedded = 0x0800,       // Is embedded in expression (no semi)
    ParseMayFold = 0x0400,        // The variable may carry a fold clause: a module's global
    ParseInList = 0x0200,         // A comma ends the value: a parameter, whose list the comma continues
    ParseMayThreadLocal = 0x0100, // The variable may be '@threadlocal' or '@workgroup': a module's global
    ParseMayUsing = 0x0080,       // The variable may be bound by a pattern a function runs: a local, 'let rest using prefix("GET ") = line'
    ParseMemberEnd = 0x0040,      // A member of a type's braces: a signature's ';' may be left off before the '}'
};

// parsebuild.c
// Does this source path name a build description, by its extension?
int parseIsBuildDesc(char *path);
// Read the build description at opt->srcpath, before generation is set up,
// since its 'build' line decides whether the output is optimised
BuildDesc *parseBuildDesc(ConeOptions *opt);
// The import line a described module writes for this name, or NULL
BuildImport *parseBuildFindImport(BuildModule *build, Name *name);
// The entry that stands for the module an import line's file draws: an include
// file, whose own imports the description's package lines answer
BuildModule *parseBuildImportModule(BuildImport *import);

// parsemod.c
// Set up the name table and the lexer, which a build description needs too
void parseInit(ConeOptions *opt);
ProgramNode *parsePgm(ConeOptions *opt, BuildDesc *desc);
// Parse a generated include file's text as the module it declares, beside the
// root it stands for, for the generator's self-check. Returns that module and
// then the modules its nested blocks declare, none added to the program's
Nodes *parseIncludeCheck(ProgramNode *pgm, BuildDesc *desc, char *text, char *url);
// folder + name, where folder carries its trailing slash
char *parsePathJoin(char *folder, char *name);
// Consume a 'pub' that precedes a declaration, returning FlagPub, or 0
uint16_t parsePub();
// Consume a 'static' that precedes a declaration, returning FlagStatic, or 0
uint16_t parseStatic();
// Report 'static' on a declaration that has no per-instance copies to share
void parseBadStatic(uint16_t staticflag);
// Parse a '@c' marker, if the lexer is on one, into dclinfo's facts and string:
// on a module ('onmod') the string is a prefix, on a fn the whole symbol
int parseCAttr(DclInfo *dclinfo, int onmod);
// Report 'extern' on an inline or generic fn, whose body its user must have
void parseExternFnCheck(FnDclNode *fn);
// A module's 'fn' or global, added to the module
INode *parseFnOrVar(ParseState *parse, uint16_t flags);
// Skip a declaration's '{ ... }' whole, or resync at the next ';'
void parseSkipDclBody();
// Report a bodiless 'trust' that is no 'extern', with nothing to vouch for
void parseTrustBodyCheck(FnDclNode *fn);

// parsefnflow.c
INode *parseFn(ParseState *parse, uint16_t mayflags);
// Parse a macro declaration; 'member' when it is declared in a type
MacroDclNode *parseMacro(ParseState *parse, int member);
// Parse a list of generic variables and add to the genericnode; a struct's
// lifetimes among them go to '*lifes' (NULL refuses them), and a type
// parameter's lifetime bounds, '[T + 'a]', to '*bounds' (NULL refuses them)
Nodes *parseGenericParms(ParseState *parse, int annotate, LifeParms **lifes, LifeOrder **bounds);
// Parse a 'where' clause, with the lexer on 'where', into '*wherep', and its
// lifetime comparisons into '*orderp' (NULL refuses them), with its type
// parameters' lifetime bounds, 'T + 'a', where 'bounds' allows them
void parseWhere(ParseState *parse, Nodes **wherep, LifeOrder **orderp, int bounds);
// Parse the condition on one entry of a type's 'is' list, with the lexer on
// its 'if' ('is Move if T is Move'), read as a 'where' clause's is. NULL,
// reported, where it is refused.
INode *parseIsCondition(ParseState *parse);
INode *parseIf(ParseState *parse);
INode *parseMatch(ParseState *parse);
INode *parseWhile(ParseState *parse, Name *lifesym, int stmtflag);
INode *parseEach(ParseState *parse, Name *lifesym, int stmtflag);
// The entry of '<-' that begins with 'each' (lexer on the 'each'): 'each src',
// draining a source, or 'each x in src [if cond] yield v', the loop's own header
// and the value each pass appends. An EachEntryTag holding the loop.
INode *parseEachEntry(ParseState *parse);
// The same entry with 'parallel' before its 'each' (the lexer on the 'each'): the
// parallel builder, 'List[T]() <- parallel each x in src [if c] yield v'
INode *parseParallelEachEntry(ParseState *parse);
// The filter of a loop header, 'if cond', after the source: the condition, or
// NULL where the lexer is not on an 'if'. A header that takes one reads it with
// this, then builds the statement that skips the items it rejects with
// parseEachFilterStmt, which goes first in the body, after the pass's variables.
INode *parseEachFilter(ParseState *parse);
INode *parseEachFilterStmt(INode *condexp, Name *lifesym);
// Parse an expression block
INode *parseExprBlock(ParseState *parse, int isloop);
// Where a block stands, for the ';' of its last line: its value is used (no ';'), is not
// used (the ';' stays), or is read off the line (a closure's, either)
enum { TailUnused = 0, TailUsed = 1, TailFree = 2 };
void parseTailCheck(INode *node, int used);
INode *parseLifetime(ParseState *parse, int stmtflag);

// parseexpr.c
INode *parseSimpleExpr(ParseState *parse);
// Report '...' (the lexer on it) as the retired range operator it is
void parseRangeEllipsis(void);
void parseRangeBare(void);
// Parse an operand of a comparison: everything that binds tighter than one
INode *parseOr(ParseState *parse);
// Parse an operand that binds tighter than bitwise or, '|': a case's patterns are
// joined by a top-level '|'
INode *parseXor(ParseState *parse);
// The arguments inside the '(' or '[' the lexer is on, through the closing token
Nodes *parseArgs(ParseState *parse);
// Finish a simple expression whose first operand parseOr has already parsed
INode *parseSimpleExprFrom(ParseState *parse, INode *lhnode);
// The method a comparison token names ("==", "<", ...), or NULL
char *parseCmpOp();
INode *parseAnyExpr(ParseState *parse);
// Parse a name use: one identifier
INode *parseNameUse(ParseState *parse);
// Parse a '.'-based member access or namespace hop, applied to an existing node
INode *parseDotCall(ParseState *parse, INode *node, uint16_t flags);
// Parse a term: literal, identifier, etc.
INode *parseTerm(ParseState *parse);
// Parse a prefix operator
INode *parsePrefix(ParseState *parse);
// Parse a term and its suffixes: a name, a call, a member of one
INode *parseSuffixTerm(ParseState *parse);
// A pattern a function runs, with the lexer on 'using' (parsefnflow.c): the call after it, or NULL.
// parseUsingMatchee puts the matched value in as the call's first argument
FnCallNode *parseUsingCall(ParseState *parse);
void parseUsingMatchee(FnCallNode *call, INode *matchee);
// The type a 'using' binding takes: the Some of the Option its function gives
INode *parseUsingSome(FnCallNode *call);

// parsetype.c
INode *parsePerm();

// Parse the permission a declaration carries, defaulting to 'defperm'
INode *parseDclWord();
INode *parseDclPerm(PermNode *defperm);
VarDclNode *parseVarDcl(ParseState *parse, PermNode *defperm, uint16_t flags);
void parseNoteLocal(ParseState *parse, Name *name);
// Consume a '@threadlocal' or '@workgroup', if the lexer is on one, returning
// the declaration fact it states (DclThreadLocal, DclWorkgroup) where
// 'allowed' -- a module's global -- else 0. Anywhere else it is reported
uint16_t parseStorageAttr(int allowed);
// What a fold clause's site does with a 'pub': gives the clause a visibility of
// its own (a module's global, an import), refuses it (a field), or reads it and
// drops it with a clause the site has refused whole already
enum FoldPub { FoldNoPub, FoldMayPub, FoldRecover };
// Is the lexer on a fold clause: its 'use', or the 'pub' written before it?
int parseIsFoldClause();
// Parse a fold clause, with the lexer on its 'use' or on the 'pub' before it
FoldClause *parseFoldClause(ParseState *parse, int maypub);
// Parse a module's standalone 'use' -- of an enum or of a submodule -- with the
// lexer on the 'use'. 'pubflag' is the 'pub' written before it.
ModUseNode *parseModUse(ParseState *parse, uint16_t pubflag);
// A 'const' in a type's braces ('member') may omit the ';' before the '}'
ConstDclNode *parseConstDcl(ParseState *parse, int member);
// Parse a function's signature; 'reftype' for the one after '&fn', which may
// be a function-reference type with unnamed parameters
INode *parseFnSig(ParseState *parse, int reftype);
// Settle a '&fn' signature's parameters once it is known whether it is a type
// ('istype': no body follows) or an anonymous function's
void parseFnSigSettle(ParseState *parse, FnSigNode *sig, int istype);
// Parse a signature written bare, with the lexer on its 'fn', as a generic
// bound or a 'where' clause's: 'F: fn(a: &T, b: &T) i32'
INode *parseFnBound(ParseState *parse);
INode *parseStruct(ParseState *parse, uint16_t flags);
INode *parseType(ParseState *parse);
// Is the lexer on a token that may begin a type expression?
int parseIsTypeStart();
INode *parseTypeReq(ParseState *parse, char *after);
// A type's name: a name, a path through namespaces, or a generic's instance
INode *parseTypeName(ParseState *parse);
// A trait's brackets take 'Name = Type', an associated type's equality, after
// the positional arguments
int parseIsAssocEq();
INode *parseAssocEq(ParseState *parse);
// Add an argument of a bracketed list, refusing a positional one after an
// equality. 'named' is set once an equality has been added
void parseAddTypeArg(Nodes **args, INode *arg, int *named);
// 'alias Name = target;'
AliasDclNode *parseAlias(ParseState *parse);

// parsehelper.c for statement/block start/end processing
// Skip to next statement for error recovery
void parseSkipToNextStmt();
// Is this end-of-statement? if ';', '}', or end-of-file
int parseIsEndOfStatement();
// Require the ';' that ends every statement not ending in a block
void parseEndOfStatement();
// The end of a member of a type's braces: its ';', or the '}' that closes the body
void parseEndOfMember();
// Return true if a block starts here: '{', or the ':' the language no longer has
int parseHasBlock();
// Expect '{' and consume it
void parseBlockStart();
// Are we at end of block yet? If so, consume '}'
int parseBlockEnd();
// Expect closing token (e.g., right parenthesis). If not found, search for it or '}' or ';'
void parseCloseTok(uint16_t closetok);
// Record the span of the statement just parsed, from 'start' (its 'pub', where
// written) and 'kw' (the token after that) to the end of its last token, in the
// list '*listp' points to. A function's or variable's body is the one parseFn or
// parseVarDcl just read
DclSpan *parseSpan(ParseState *parse, DclSpans **listp, INode *node, char *start, char *kw, uint16_t kind);

// parsemeta.c: '#if' on facts of the build, resolved while parsing. The four
// places a list of items is read (a module, a type's braces, an 'extern' block,
// a block of statements) each give parseHashIf the function that reads their
// items. It is called with the lexer after a branch's '{', and reads through the
// matching '}'; 'mode' says what the build does with the branch. When it does not
// take it (MetaUntaken), parse->mod is a scratch module that keeps and binds
// nothing, and the function reads into scratch of its own for anything else it
// would add to. A condition that asks what a type parameter is leaves the choice
// to a generic's clone (MetaDeferred): the branch is read as real code. A place
// that holds its branches in a list of their own (a block's statements) returns
// the branch as a block, and one that keeps them in the enclosing list (a type's
// braces) returns NULL and asks parseMetaMemberCond for the condition each member
// it added exists under.
#define MetaUntaken  0
#define MetaTaken    1
#define MetaDeferred 2
typedef INode *(*MetaBranchFn)(ParseState *parse, void *ctx, int mode);
// The options the facts come from
void parseMetaInit(ConeOptions *opt);
// A chain, with the lexer on its '#if'. A place that cannot hold a question about a
// type gives 'nodefer', what is said of one; the deferred chain, if any, is returned
INode *parseHashIf(ParseState *parse, MetaBranchFn branch, void *ctx, const char *nodefer, const char *nomix);
// What a function body's '#if' chain is told when it asks about both the build and a type
extern const char parseMixBodyMsg[];
// The condition a member added by a deferred branch exists under (a fresh copy for each call)
INode *parseMetaMemberCond(void);
// A chain that gives a value, with the lexer on its '#if'
INode *parseHashIfExpr(ParseState *parse);
// A '#elif' or '#else' met where no chain is waiting for it: reported and read past
void parseMetaStray(ParseState *parse);
// '#size(T)' or '#align(T)' in expression position, with the lexer on the word
INode *parseMetaLayout(ParseState *parse);
// '#os', '#arch', '#debug', '#defined' or '#define' met outside a '#if' condition: reported and passed
void parseMetaFactStray(void);

// parsemeta.c: '#each' and the meta variables, in a function body. '#each #x in list { body }'
// reads its body again for each item of the list with '#x' bound to it, each pass a block of its
// own added to 'blk'; the lexer is on the '#each'. A list is '[a, b]' of values, '(T, U)' of types or
// a meta constant. 'let #n = 3;' and 'var #i = 0;' declare numbers (or lists) that '#i += 1;' changes
// as the passes are read, in order; a '#name' used as a value is what it holds then
void parseHashEach(ParseState *parse, BlockNode *blk);
// '#embed("path")': a string literal holding a file's bytes, read as the file is named relative to the declaring file
INode *parseMetaEmbed(ParseState *parse);
// Is the lexer on the 'let' or 'var' of a meta variable, 'let #n'?
int parseMetaIsDecl(void);
void parseMetaDecl(ParseState *parse);
// Is the lexer on a meta variable being given a value, '#i += 1'?
int parseMetaIsAssign(void);
void parseMetaAssign(ParseState *parse);
// A meta variable met as a term
INode *parseMetaTerm(ParseState *parse);
// Is a meta variable the '#f' of a '#each #f in #fields(T)' being read? 'x.#f' splices its field
int parseMetaIsFieldVar(Name *name);
// '#each #f in #fields(T) { members }' in a generic struct's braces, the lexer on the '#each': 'items'
// reads the members through the '}', and each is marked as the loop's (made once per field of T)
typedef void (*MetaMembersFn)(ParseState *parse, void *ctx);
INode *parseHashEachArg(ParseState *parse);
INode *parseArgValue(ParseState *parse);
void parseHashEachMembers(ParseState *parse, StructNode *strnode, MetaMembersFn items, void *ctx);
// Does a generated member's name begin here ('#f' of a loop, or '#name(...)'), and reading it:
// the name the template holds it under, and what the instance joins to a field's name
int parseMetaIsGenName(void);
Name *parseMetaGenName(ParseState *parse, GenName **out);
// A block of statements keeps the meta variables it declares to itself: the mark taken as it
// begins is given back as it ends
uint32_t parseMetaScope(void);
void parseMetaScopeEnd(uint32_t mark);

#endif
