/** Main program file
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "conec.h"
#include "coneopts.h"
#include "shared/fileio.h"
#include "ir/nametbl.h"
#include "ir/ir.h"
#include "ir/flowloan.h"
#include "shared/error.h"
#include "shared/timer.h"
#include "parser/lexer.h"
#include "parser/parser.h"
#include "genllvm/genllvm.h"
#include "ir/incfile.h"

#include <stdio.h>
#include <string.h>
#include <assert.h>

// Make the method bodies generic type instances left for a use (ir/stmt/fnbody.h)
// as what is checked refers to them, until nothing more is referred to. A loan
// walk may make more of them, and a body made may leave a walk waiting
static void settleBodies(void) {
    do {
        fnBodyDrain();
        // Every method of an arena the program's bodies call has been checked: the types an
        // arena may finalize are known (a body a walk makes after this is counted, not waited for)
        shapeArenaClose();
        shapeWalkDeferred();
    } while (fnBodyPending());
}

// Run all semantic analysis passes against the AST/IR (after parse and before gen)
void doAnalysis(ConeOptions *opt, ProgramNode **pgm) {

    // Which functions are this compile's own: those of files beside or under the root file
    INode *rootmod = (*pgm)->modules && (*pgm)->modules->used ? nodesGet((*pgm)->modules, 0) : NULL;
    flowOwnDir = NULL;
    if (rootmod && rootmod->lexer && rootmod->lexer->url) {
        size_t len = strlen(rootmod->lexer->url);
        while (len > 0 && rootmod->lexer->url[len - 1] != '/' && rootmod->lexer->url[len - 1] != '\\')
            --len;
        flowOwnDir = (char *)memAllocBlk(len + 1);
        memcpy(flowOwnDir, rootmod->lexer->url, len);
        flowOwnDir[len] = '\0';
    }

    // Which default copies must be made as they are copied (ir/stmt/fnbody.h)
    fnBodyExportRoot = opt->library ? (ModuleNode*)rootmod : NULL;

    // Resolve all name uses to their appropriate declaration
    // Note: Some nodes may be replaced (e.g., 'a' to 'self.a')
    NameResState nstate;
    nstate.mod = NULL;
    nstate.typenode = NULL;
    nstate.loopblock = NULL;
    nstate.outerloop = NULL;
    nstate.macromethod = NULL;
    nstate.expander = NULL;
    nstate.sigfn = NULL;
    nstate.scope = 0;
    nstate.closure = NULL;
    nstate.declaring = NULL;
    inodeNameRes(&nstate, (INode**)pgm);
    if (errors) {
        // Name resolution reporting a bad program is one of the two places a
        // phase returns early, so it is one of the two places to check that it
        // left nothing empty behind it
        if (opt->check_tree)
            inodeCheckTree((INode*)*pgm);
        return;
    }

    // Apply syntactic sugar, and perform type inference/check.
    //
    // A second walk of the whole program, not a continuation of the first: name
    // resolution is complete and every name is bound, which is what lets this
    // pass assume a declaration exists wherever one is named.
    //
    // Where the first walk is eager and in source order, this one is
    // demand-driven. Reaching a name analyzes the declaration it names before
    // carrying on, so declarations are analyzed in dependency order and each is
    // analyzed once, however many places reach it. A module iterates its
    // declarations to be sure every one is reached; it does not decide the
    // order. See compiler/c/doc/phases/type-check.md.
    //
    // Along the way:
    // - Macros and generic instantiations are substituted, and the instance is
    //   analyzed as any other declaration would be
    // - Nodes are lowered, injected and replaced, particularly fncall; lowering
    //   is what establishes a node's type, so it belongs to this pass alone
    // - Types fill in infectious information as they are laid out: move
    //   semantics, lifetimes, thread-bound, subtype and inheritance relations
    // - A type reached while it is still being laid out answers what it can --
    //   its identity, but not a size, which is what makes a linked list
    //   expressible and a by-value cycle an error
    // - Data flow analysis runs on each function body as that function's own
    //   type check closes
    // Every field initialised, scope included: blockTypeCheck increments it and
    // clonePushState reads it, so leaving it out is an uninitialised stack read
    // on every compile.
    TypeCheckState tstate;
    tstate.typenode = NULL;
    tstate.fn = NULL;
    tstate.scope = 0;
    tstate.extend = NULL;
    inodeTypeCheckAny(&tstate, (INode**)pgm);
    // The loan walks that waited for a type's methods to be checked, to say
    // whether it changes shape, and the types that declare it against what the
    // methods say (ir/shapeinfer.c)
    settleBodies();
    shapeDeclaredCheck();
    // The values made virtual references marked '+ ShapeKeeping' before a body
    // they are held to was checked (ir/shapeinfer.c)
    shapeKeepDeferred();
    settleBodies();
    // Where a traced reference may be held: judged over the places type check
    // noted, now that every type is laid out (ir/types/region.c)
    regionTracedCheckAll();
    // What crosses threads, where a struct it reaches was not laid out when
    // the instance asking was made (ir/meta/generic.c)
    genericSendableCheckAll();
    // What a message or an actor's initializer carries to the actor's thread
    // (ir/types/actor.c)
    actorCheckAll();
    settleBodies();
    // The calls a 'parallel each' body made of a function that writes a global
    // (ir/exp/pareach.c)
    parallelHelperGlobalsCheckAll();
    settleBodies();
    // A module global's type must be Shareable (ir/stmt/vardcl.c)
    globalShareCheckAll();

    if (opt->check_tree)
        inodeCheckTree((INode*)*pgm);
}

static int writeFile(char *path, char *text, size_t len) {
    FILE *file = fopen(path, "wb");
    if (file == NULL)
        return 0;
    size_t written = fwrite(text, 1, len, file);
    return fclose(file) == 0 && written == len;
}

// Where the package's include file goes: <package>.cone in the output
// directory [Jon 25 Sep, Q3]. NULL, reported, where that is a source file of
// this compile, which it must never overwrite
static char *includeFilePath(ConeOptions *opt, ProgramNode *pgm) {
    ModuleNode *root = (ModuleNode*)nodesGet(pgm->modules, 0);
    char *path = fileMakePath(opt->output, &root->namesym->namestr, "cone");
    char *canon = fileCanonicalPath(path);
    if (pgmFindFile(pgm, nametblFind(canon, strlen(canon)))) {
        errorMsg(ErrorIncWrite,
            "Package %s's include file would be written to %s, which is a source file of this compile. Name another output directory.",
            &root->namesym->namestr, path);
        return NULL;
    }
    return path;
}

// Write the package's include file to 'path', once it parses and name-resolves
// as the package's module: the self-check, which turns a fault of the
// generator into a compile error here rather than a failure in some importer's
// build
static void writeIncludeFile(ConeOptions *opt, ProgramNode *pgm, BuildDesc *desc, char *path, char *text, size_t len) {
    ModuleNode *root = (ModuleNode*)nodesGet(pgm->modules, 0);

    // Its imports are answered as the root's are: by the root's import lines
    // in a described build, and from the root's own folder otherwise. What the
    // check reports is located in the file the text is written to when the
    // check fails
    char *rejected = fileMakePath(opt->output, &root->namesym->namestr, "cone.rejected");
    char *url = rejected;
    if (desc == NULL && root->lexer && root->lexer->url) {
        char *rooturl = root->lexer->url;
        size_t folder = fileFolder(rooturl);
        url = memAllocStr(rooturl, folder + strlen(&root->namesym->namestr) + 32);
        url[folder] = '\0';
        strcat(url, &root->namesym->namestr);
        strcat(url, ".include.cone");
    }
    int before = errors;
    stdlibIncludeChecking = 1;
    Nodes *check = parseIncludeCheck(pgm, desc, text, url);
    if (errors == before)
        pgmNameResAlone(pgm, check);
    stdlibIncludeChecking = 0;
    if (errors != before) {
        if (!opt->check)
            writeFile(rejected, text, len);
        if (opt->check)
            errorMsg(ErrorIncCheck,
                "The include file generated for package %s does not parse and name-resolve as %s's module, so it could not be written. The generator cannot yet write what this package needs.",
                &root->namesym->namestr, &root->namesym->namestr);
        else
            errorMsg(ErrorIncCheck,
                "The include file generated for package %s does not parse and name-resolve as %s's module, so it is not written; what was generated is in %s. The generator cannot yet write what this package needs.",
                &root->namesym->namestr, &root->namesym->namestr, rejected);
        return;
    }
    // --check runs the self-check above and writes nothing
    if (!opt->check && !writeFile(path, text, len))
        errorMsg(ErrorIncWrite, "Package %s's include file cannot be written to %s.",
            &root->namesym->namestr, path);
}

int main(int argc, char **argv) {
    ConeOptions coneopt;
    GenState gen;
    int ok;

    // Get compiler's options from passed arguments
    ok = coneOptSet(&coneopt, &argc, argv);
    if (ok <= 0)
        exit(ok == 0 ? 0 : ExitOpts);
    // Not a compile: the bitcode files of earlier --lto compiles, linked
    if (coneopt.ltolink) {
        if (argc < 2)
            errorExit(ExitOpts, "Specify the bitcode files to link.");
        exit(genlLtoLink(&coneopt, argc - 1, argv + 1) ? ExitGen : 0);
    }
    if (argc < 2)
        errorExit(ExitOpts, "Specify a Cone program to compile.");
    coneopt.srcpath = argv[1];
    coneopt.srcname = fileName(coneopt.srcpath);
    intrinsicForceFallback = coneopt.intrinsic_fallback;
    awaitDirect = coneopt.await_direct;
    fnBodyAll = coneopt.allmethods;
    fnBodyImportedEager = coneopt.report_trust || coneopt.warn_index_star || coneopt.warn_unused_var;
    derefWarnIndexStar = coneopt.warn_index_star;
    blockWarnUnusedVar = coneopt.warn_unused_var;
    timerFine = coneopt.verbosity > 0;
    flowGateCountAll = coneopt.verbosity > 1;

    // A build description names the package's files and modules and says what
    // to build. Its 'build' line decides whether the output is optimised, which
    // generation's setup reads, so it is read first, and nothing is compiled
    // against a description that could not be read
    parseInit(&coneopt);
    BuildDesc *desc = NULL;
    if (parseIsBuildDesc(coneopt.srcpath)) {
        desc = parseBuildDesc(&coneopt);
        if (errors)
            errorSummary();
    }

    // We set up generation early because we need target info, e.g.: pointer size
    timerBegin(SetupTimer);
    genSetup(&gen, &coneopt);
    flowGpu = coneopt.gpu;

    // Parse source file, do semantic analysis, and generate code
    timerBegin(ParseTimer);
    ProgramNode* pgmnode = parsePgm(&coneopt, desc);
    // What the parser recorded of where the root's declarations sit, which the
    // include file is copied from, measured before anything depends on it
    if (coneopt.print_spans)
        dclSpanPrintModule((ModuleNode*)nodesGet(pgmnode->modules, 0));
    if (coneopt.print_docs) {
        if (errors == 0)
            dclDocsPrint((ModuleNode*)nodesGet(pgmnode->modules, 0), !coneopt.docs_private);
        errorSummary();
        return 0;
    }
    if (errors == 0) {
        timerBegin(SemTimer);
        doAnalysis(&coneopt, &pgmnode);
        // Nothing generated will say what a kernel reaches: report the GPU
        // refusals held (flowloan.h)
        if (flowGpu && (errors != 0 || coneopt.report_trust))
            loanGpuHeldFlush(NULL, NULL);
        if (errors == 0 && coneopt.report_trust) {
            trustReport((INode*)pgmnode);
            // A library's include file is still written, so that what imports it can be
            // reported against it (tools/trustmap.py); nothing else is generated
            if (desc && desc->library) {
                size_t inclen = 0;
                char *inctext = incFileGenerate(pgmnode, &inclen);
                if (inctext && errors == 0)
                    writeIncludeFile(&coneopt, pgmnode, desc, includeFilePath(&coneopt, pgmnode), inctext, inclen);
            }
        } else if (errors == 0) {
            timerBegin(GenTimer);
            if (coneopt.print_ir && !coneopt.check)
                inodePrint(coneopt.output, coneopt.srcname, (INode*)pgmnode);
            // A library's include file is generated from the analysed program,
            // before anything is generated, so that what it cannot declare
            // fails the compile. It is checked and written last, since checking
            // parses and resolves a module beside the program's
            char *inctext = NULL, *incpath = NULL;
            size_t inclen = 0;
            if ((desc && desc->library) || coneopt.emit_include) {
                inctext = incFileGenerate(pgmnode, &inclen);
                if (inctext)
                    incpath = includeFilePath(&coneopt, pgmnode);
                // Generation, which would say what a kernel reaches, will not
                // run: report the GPU refusals held (flowloan.h)
                if (flowGpu && errors != 0)
                    loanGpuHeldFlush(NULL, NULL);
            }
            if (errors == 0) {
                genpgm(&gen, pgmnode);
                genClose(&gen);
                if (incpath)
                    writeIncludeFile(&coneopt, pgmnode, desc, incpath, inctext, inclen);
            }
        }
    }
    timerBegin(TimerCount);

    // Close up everything necessary
    if (coneopt.verbosity > 0)
        timerPrint();
    if (coneopt.verbosity > 1) {
        flowGatePrint();
        flowPathPrint();
        dropPrint();
    }
    nameUseShadowNotes();
    errorSummary();
}
