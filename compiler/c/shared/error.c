/** Error Handling
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "error.h"
#include "timer.h"
#include "../parser/lexer.h"
#include "../ir/ir.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>

int errors = 0;
int errorsPassedOver = 0;
int warnings = 0;
// Non-zero while code is checked as a trial (error.h): a diagnostic is counted
// and not printed
int errorSilent = 0;
uint32_t errorTrialMark = 0;
// Inside a loud window: how deep, and the diagnostics it reported
static int errorLoudDepth = 0;
static int errorsLoud = 0;
static int warningsLoud = 0;

void errorTrialBegin(ErrorTrial *trial, uint32_t mark) {
    trial->errors = errors;
    trial->warnings = warnings;
    trial->loudErrors = errorsLoud;
    trial->loudWarnings = warningsLoud;
    trial->mark = mark;
    trial->svmark = errorTrialMark;
    if (errorSilent == 0)
        errorTrialMark = mark;
    ++errorSilent;
}

int errorTrialEnd(ErrorTrial *trial) {
    --errorSilent;
    if (errorSilent == 0)
        errorTrialMark = trial->svmark;
    int loudErrors = errorsLoud - trial->loudErrors;
    int own = (errors - trial->errors) - loudErrors;
    errors = trial->errors + loudErrors;
    warnings = trial->warnings + (warningsLoud - trial->loudWarnings);
    return own == 0;
}

int errorLoudBegin(void) {
    int saved = errorSilent;
    errorSilent = 0;
    ++errorLoudDepth;
    return saved;
}

void errorLoudEnd(int saved) {
    --errorLoudDepth;
    errorSilent = saved;
}

int errorsOwn(void) {
    return errors - errorsLoud;
}

// The source lines errors were reported on, as the lexer's pointer to each
static char **errorLines = NULL;
static size_t errorLinesUsed = 0;
static size_t errorLinesAvail = 0;

static void errorLineKeep(char *linep) {
    if (errorLinesUsed == errorLinesAvail) {
        errorLinesAvail = errorLinesAvail ? 2 * errorLinesAvail : 16;
        errorLines = (char**)realloc(errorLines, errorLinesAvail * sizeof(char*));
        if (errorLines == NULL)
            errorExit(ExitMem, "Out of memory");
    }
    errorLines[errorLinesUsed++] = linep;
}

char *errorLine(size_t n) {
    return n < errorLinesUsed ? errorLines[n] : NULL;
}

// Send an error message to stderr
void errorExit(int exitcode, const char *msg, ...) {
    // Do a formatted output, passing along all args
    va_list argptr;
    va_start(argptr, msg);
    vfprintf(stderr, msg, argptr);
    va_end(argptr);
    fputs("\n", stderr);

    // Exit with return code.
    // Nothing waits on stdin here: a Debug build that paused for a keystroke
    // would block every test case until its timeout.
    exit(exitcode);
}

const ExplainEntry *explainFind(int code) {
    for (int i = 0; i < explainCount; ++i)
        if (explainTable[i].code == code)
            return &explainTable[i];
    return NULL;
}

int explainPrint(int code) {
    const ExplainEntry *e = explainFind(code);
    if (!e) {
        printf("No diagnostic has the code %d.\n", code);
        return ExitOpts;
    }
    if (e->text) {
        fputs(e->text, stdout);
        return 0;
    }
    printf("%s %d (%s): %s\n", code < WarnCode ? "Error" : "Warning", code, e->name, e->brief);
    printf("No explanation is written yet.\n");
    return 0;
}

// The first time a code that has an explanation is reported in a run, point at it
static uint8_t *errorHinted = NULL;
static void errorHint(int code) {
    if (errorSilent || code == Uncounted)
        return;
    const ExplainEntry *e = explainFind(code);
    if (!e || !e->text)
        return;
    if (!errorHinted)
        errorHinted = (uint8_t*)calloc(Uncounted + 1, 1);
    if (!errorHinted || errorHinted[code])
        return;
    errorHinted[code] = 1;
    fprintf(stderr, "  (conec --explain %d for more)\n", code);
}

// Send an error message to stderr
void errorOut(int code, const char *msg, va_list args) {
    // Prefix for error message
    if (code < WarnCode) {
        errors++;
        if (!errorSilent && errorLoudDepth)
            errorsLoud++;
        if (!errorSilent)
            fprintf(stderr, "Error %d: ", code);
    }
    else if (code < Uncounted) {
        warnings++;
        if (!errorSilent && errorLoudDepth)
            warningsLoud++;
        if (!errorSilent)
            fprintf(stderr, "Warning %d: ", code);
    }
    if (errorSilent)
        return;

    // Do a formatted output of message, passing along all args
    vfprintf(stderr, msg, args);
    fputs("\n", stderr);
}

// Duplicate suppression. A diagnostic with the same code, source position (and the
// instantiation and '#each' pass it was made in) and message text as one already
// reported is dropped, with the notes that follow it. A later walk over a function
// (the flow walk made again at the end of type check, for a verdict it withheld)
// reports what the first did not, and must not report twice what both do. Silent
// trial diagnostics are neither recorded nor dropped: they are counted.
static uint64_t *errorSeen = NULL;
static size_t errorSeenCap = 0;
static size_t errorSeenUsed = 0;
// The last counted diagnostic was a duplicate: the notes after it are dropped too
static int errorDupLast = 0;

static uint64_t errorHashMix(uint64_t h, uint64_t v) {
    h ^= v;
    h *= 1099511628211ULL;
    return h;
}

// Whether this error was reported before; records it if not
static int errorIsDup(int code, const char *url, uint32_t line, uint32_t col, const void *inst, const char *msg, va_list args) {
    va_list copy;
    va_copy(copy, args);
    char small[512];
    int n = vsnprintf(small, sizeof(small), msg, copy);
    va_end(copy);
    char *text = small;
    char *big = NULL;
    if (n >= (int)sizeof(small)) {
        big = (char *)malloc((size_t)n + 1);
        if (big) {
            va_copy(copy, args);
            vsnprintf(big, (size_t)n + 1, msg, copy);
            va_end(copy);
            text = big;
        }
    }
    uint64_t h = 1469598103934665603ULL;
    h = errorHashMix(h, (uint64_t)code);
    h = errorHashMix(h, ((uint64_t)line << 20) ^ (uint64_t)col);
    for (const char *u = url; u && *u; ++u)
        h = errorHashMix(h, (uint64_t)(unsigned char)*u);
    h = errorHashMix(h, (uint64_t)(uintptr_t)inst);
    for (EachPass *pass = errorEachPass; pass; pass = pass->outer) {
        h = errorHashMix(h, (uint64_t)(uintptr_t)pass->loop);
        h = errorHashMix(h, (uint64_t)pass->pass);
    }
    for (char *c = text; *c; ++c)
        h = errorHashMix(h, (uint64_t)(unsigned char)*c);
    free(big);
    if (h == 0)
        h = 1;
    if ((errorSeenUsed + 1) * 2 > errorSeenCap) {
        size_t ncap = errorSeenCap ? errorSeenCap * 2 : 256;
        uint64_t *nseen = (uint64_t *)calloc(ncap, sizeof(uint64_t));
        if (nseen == NULL)
            errorExit(ExitMem, "Out of memory");
        for (size_t i = 0; i < errorSeenCap; ++i) {
            if (errorSeen[i]) {
                size_t j = errorSeen[i] & (ncap - 1);
                while (nseen[j])
                    j = (j + 1) & (ncap - 1);
                nseen[j] = errorSeen[i];
            }
        }
        free(errorSeen);
        errorSeen = nseen;
        errorSeenCap = ncap;
    }
    size_t i = h & (errorSeenCap - 1);
    while (errorSeen[i]) {
        if (errorSeen[i] == h)
            return 1;
        i = (i + 1) & (errorSeenCap - 1);
    }
    errorSeen[i] = h;
    ++errorSeenUsed;
    return 0;
}

// Whether to drop a diagnostic or a note: a note follows its error's fate
static int errorDrop(int code, const char *url, uint32_t line, uint32_t col, const void *inst, const char *msg, va_list args) {
    if (errorSilent)
        return 0;
    if (code >= Uncounted)
        return errorDupLast;
    if (code >= WarnCode) {
        errorDupLast = 0;
        return 0;
    }
    errorDupLast = errorIsDup(code, url, line, col, inst, msg, args);
    return errorDupLast;
}

// Send an error message plus code context to stderr
void errorOutCode(char *tokp, uint32_t linenbr, char *linep, char *url, int code, const char *msg, va_list args) {
    char *srcp;
    int pos;

    // Send out the error message and count
    errorOut(code, msg, args);
    if (errorSilent)
        return;
    if (code < WarnCode && !errorLoudDepth)
        errorLineKeep(linep);

    // Reflect the source code line
    fputs(" --> ", stderr);
    srcp = linep;
    while (*srcp && *srcp!='\n')
        fputc(*srcp++, stderr);
    fputc('\n', stderr);

    // Depict where error message applies along with source file/pos info.
    // Pad and count one column per character, not per byte: a UTF-8
    // continuation byte (10xxxxxx) belongs to the character before it, so
    // counting it would push the caret right of what it points at.
    fprintf(stderr, "     ");
    pos = 1;
    for (srcp = linep; srcp < tokp; ++srcp) {
        if ((*srcp & 0xC0) == 0x80)
            continue;
        fputc(*srcp == '\t' ? '\t' : ' ', stderr);
        ++pos;
    }
    fprintf(stderr, "^--- %s:%d:%d\n", url, linenbr, pos);
    errorHint(code);
}

// How many frames of an instantiation trace are worth printing.
//
// A node cloned by a generic instantiation or a macro expansion remembers what
// expanded it, and that chain is as long as the expansion nested. Ordinary code
// nests one or two deep, so the whole chain is worth showing. An expansion that
// never terminates nests until ErrorInstDepth stops it, and printing all of it
// would bury the diagnostic itself under hundreds of identical frames.
#define ErrorInstTraceMax 4

// A position in a source the compiler generated (Lexer.genat) is reported at
// the declaration it was generated from, and then the generated line itself
// is shown, so that what went wrong can still be seen
static void errorOutGen(Lexer *lexer, char *tokp, char *linep, int code, const char *msg, va_list args) {
    INode *at = lexer->genat;
    errorOutCode(at->srcp, at->linenbr, at->linep, at->lexer->url, code, msg, args);
    if (errorSilent)
        return;
    fputs("     in the code the compiler generates for it: ", stderr);
    char *srcp = linep;
    while (srcp < tokp && (*srcp == ' ' || *srcp == '\t'))
        ++srcp;
    while (*srcp && *srcp != '\n') {
        // A name no source can spell, written '`#n`', is shown as the string it reads as
        if (srcp[0] == '`' && srcp[1] == '#' && lexer->gennames) {
            char *p = srcp + 2;
            uint32_t n = 0;
            while (*p >= '0' && *p <= '9')
                n = n * 10 + (uint32_t)(*p++ - '0');
            if (p > srcp + 2 && *p == '`' && n < lexer->ngennames && lexer->gennames[n]) {
                fputs(&lexer->gennames[n]->namestr, stderr);
                srcp = p + 1;
                continue;
            }
        }
        fputc(*srcp++, stderr);
    }
    fputc('\n', stderr);
}

static void errorOutNode(INode *node, int code, const char *msg, va_list args) {
    if (errorDrop(code, node->lexer->url, node->linenbr, (uint32_t)(node->srcp - node->linep), node->instnode, msg, args))
        return;
    if (node->lexer && node->lexer->genat)
        errorOutGen(node->lexer, node->srcp, node->linep, code, msg, args);
    else
        errorOutCode(node->srcp, node->linenbr, node->linep, node->lexer->url, code, msg, args);
}

// One frame of an instantiation trace, without following the chain further
static void errorMsgFrame(INode *node, int code, const char *msg, ...) {
    va_list argptr;
    va_start(argptr, msg);
    errorOutNode(node, code, msg, argptr);
    va_end(argptr);
}

EachPass *errorEachPass = NULL;

// Say which pass of which '#each' an error was in, innermost first. Only an error
// is placed so: the notes and warnings a pass makes are not
static void errorEachNote(int code) {
    if (code == Uncounted || code >= WarnCode)
        return;
    for (EachPass *pass = errorEachPass; pass; pass = pass->outer)
        errorMsgFrame(pass->loop, Uncounted, "... in pass %u of %u of this '#each', where %s is %s",
            pass->pass, pass->npasses, pass->var, pass->item);
}

// Send an error message to stderr
void errorMsgNode(INode *node, int code, const char *msg, ...) {
    va_list argptr;
    va_start(argptr, msg);
    errorOutNode(node, code, msg, argptr);
    va_end(argptr);
    errorEachNote(code);

    // Name what instantiated this node, and what instantiated that, outward
    uint32_t shown = 0;
    for (INode *instnode = node->instnode; instnode; instnode = instnode->instnode) {
        if (shown++ == ErrorInstTraceMax) {
            uint32_t more = 0;
            for (INode *rest = instnode; rest; rest = rest->instnode)
                ++more;
            errorMsg(Uncounted, "... and %u further instantiation%s not shown", more, more == 1 ? "" : "s");
            break;
        }
        errorMsgFrame(instnode, Uncounted, "... as instantiated by this part of the source code");
    }
}

// Report at the end of the token before the lexer's current one: for what
// should have followed that token, such as the ';' that ends a statement.
// Reported at the current token instead, a missing ';' would point at the
// first token of the next line, which is not where the fix goes.
void errorMsgLexAfter(int code, const char *msg, ...) {
    va_list argptr;
    va_start(argptr, msg);
    if (errorDrop(code, lex->url, lex->prevlinenbr, (uint32_t)(lex->prevend - lex->prevlinep), NULL, msg, argptr)) {
        va_end(argptr);
        return;
    }
    if (lex->genat)
        errorOutGen(lex, lex->prevend, lex->prevlinep, code, msg, argptr);
    else
        errorOutCode(lex->prevend, lex->prevlinenbr, lex->prevlinep, lex->url, code, msg, argptr);
    va_end(argptr);
    errorEachNote(code);
}

// Report at a place in the source text of the lexer's file ('pos' is into lexer->source)
void errorMsgPos(Lexer *lexer, char *pos, int code, const char *msg, ...) {
    uint32_t line = 1;
    char *linep = lexer->source;
    for (char *p = lexer->source; p < pos && *p; ++p)
        if (*p == '\n') {
            ++line;
            linep = p + 1;
        }
    va_list argptr;
    va_start(argptr, msg);
    if (errorDrop(code, lexer->url, line, (uint32_t)(pos - linep), NULL, msg, argptr)) {
        va_end(argptr);
        return;
    }
    errorOutCode(pos, line, linep, lexer->url, code, msg, argptr);
    va_end(argptr);
}

// Send an error message to stderr
void errorMsgLex(int code, const char *msg, ...) {
    va_list argptr;
    va_start(argptr, msg);
    if (errorDrop(code, lex->url, lex->linenbr, (uint32_t)(lex->tokp - lex->linep), NULL, msg, argptr)) {
        va_end(argptr);
        return;
    }
    if (lex->genat)
        errorOutGen(lex, lex->tokp, lex->linep, code, msg, argptr);
    else
        errorOutCode(lex->tokp, lex->linenbr, lex->linep, lex->url, code, msg, argptr);
    va_end(argptr);
    errorEachNote(code);
}

// Send an error message to stderr
void errorMsg(int code, const char *msg, ...) {
    va_list argptr;
    va_start(argptr, msg);
    if (errorDrop(code, NULL, 0, 0, NULL, msg, argptr)) {
        va_end(argptr);
        return;
    }
    errorOut(code, msg, argptr);
    errorHint(code);
    va_end(argptr);
}

// Report a state the compiler had established cannot happen, and stop.
//
// This is what an 'assert(0 && "unreachable")' was doing in a Debug build and
// what it was not doing in a Release one: NDEBUG compiles the assert to
// ((void)0), so the shipping compiler carried on with a node it had just said
// was impossible -- reading it as whatever the next 'case' expected, or running
// the rest of the function on a value it could not have. That is a wrong object
// file or an access violation, either way with nothing said.
//
// It reports through errorMsgNode rather than errorExit alone so the author
// gets a source position, including the instantiation trace: a defect that only
// shows up inside a generic expansion is nearly unreportable without the code
// that expanded it. Then it exits, because the compiler has just established
// that its own invariants do not hold and anything further it produced would be
// guesswork. ExitGen is that exit: it already means "stopped, internally", and
// splitting a second code off it would enlarge the driver contract for a status
// no scenario can produce.
//
// Nothing calls this for a bad program. A condition a source can reach is a
// missing diagnostic and gets a code and a message of its own.
void errorUnreachable(INode *node, const char *msg) {
    // Inside a trial (a speculative check whose errors are dropped) the report would be
    // swallowed and the compile would stop with nothing said, so it is made loud here
    errorSilent = 0;
    errorMsgNode(node, ErrorUnreachable,
        "Compiler defect: %s. Please report this, with the source that provoked it.", msg);
    errorExit(ExitGen, "Compile abandoned: the compiler reached a state it had ruled out");
}

// Generate final message for a compile
void errorSummary() {
    if (errors > 0)
        errorExit(ExitError, "Unsuccessful compile: %d errors, %d warnings", errors, warnings);
    fprintf(stderr, "Compile finished in %.6g sec (%zu kb). %d warnings detected\n", timerSummary(), memUsed()/1024, warnings);
}
