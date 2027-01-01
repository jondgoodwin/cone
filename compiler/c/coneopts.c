/** Option handling
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "conec.h"
#include "coneopts.h"
#include "shared/options.h"
#include "shared/error.h"
#include "shared/memory.h"
#include "shared/fileio.h"
#include "shared/error.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>

// List of option ids
enum
{
    OPT_VERSION,
    OPT_HELP,
    OPT_EXPLAIN,
    OPT_DEBUG,
    OPT_BUILDFLAG,
    OPT_STRIP,
    OPT_PATHS,
    OPT_OUTPUT,
    OPT_LIBRARY,
    OPT_RUNTIMEBC,
    OPT_PIC,
    OPT_NOPIC,
    OPT_DOCS,
    OPT_DOCS_PUBLIC,
    OPT_EMIT_INCLUDE,

    OPT_SAFE,
    OPT_CPU,
    OPT_FEATURES,
    OPT_WASM,
    OPT_TRIPLE,
    OPT_STATS,
    OPT_LINK_ARCH,
    OPT_LINKER,

    OPT_VERBOSE,
    OPT_IR,
    OPT_ASM,
    OPT_LLVMIR,
    OPT_TRACE,
    OPT_WIDTH,
    OPT_IMMERR,
    OPT_VERIFY,
    OPT_FILENAMES,
    OPT_CHECKTREE,
    OPT_REPORT_TRUST,
    OPT_CHECK,
    OPT_SPANS,
    OPT_DIAG_FORMAT,
    OPT_META_IR,
    OPT_META_STEPS,
    OPT_EXTFUN,
    OPT_SIMPLEBUILTIN,
    OPT_SANITIZE,
    OPT_LINT_LLVM,
    OPT_INTRINSIC_FALLBACK,
    OPT_AWAIT_DIRECT,
    OPT_ALLMETHODS,
    OPT_WARN_INDEX_STAR,
    OPT_WARN_UNUSED_VAR,
    OPT_LAYOUT,
    OPT_PRIVATE_INSTANCES,
    OPT_NO_NOALIAS,
    OPT_LTO,
    OPT_LTO_LINK,

    OPT_BNF,
    OPT_ANTLR,
    OPT_ANTLRRAW
};

static opt_arg_t args[] =
{
    { "version", 'v', OPT_ARG_NONE, OPT_VERSION },
    { "help", 'h', OPT_ARG_NONE, OPT_HELP },
    { "explain", '\0', OPT_ARG_REQUIRED, OPT_EXPLAIN },
    { "debug", 'd', OPT_ARG_NONE, OPT_DEBUG },
    { "define", 'D', OPT_ARG_REQUIRED, OPT_BUILDFLAG },
    { "strip", 's', OPT_ARG_NONE, OPT_STRIP },
    { "path", 'p', OPT_ARG_REQUIRED, OPT_PATHS },
    { "output", 'o', OPT_ARG_REQUIRED, OPT_OUTPUT },
    { "library", 'l', OPT_ARG_NONE, OPT_LIBRARY },
    { "runtimebc", '\0', OPT_ARG_NONE, OPT_RUNTIMEBC },
    { "pic", '\0', OPT_ARG_NONE, OPT_PIC },
    { "nopic", '\0', OPT_ARG_NONE, OPT_NOPIC },
    { "docs", 'g', OPT_ARG_NONE, OPT_DOCS },
    { "docs-public", '\0', OPT_ARG_NONE, OPT_DOCS_PUBLIC },
    { "emit-include", '\0', OPT_ARG_NONE, OPT_EMIT_INCLUDE },

    { "safe", '\0', OPT_ARG_OPTIONAL, OPT_SAFE },
    { "cpu", '\0', OPT_ARG_REQUIRED, OPT_CPU },
    { "features", '\0', OPT_ARG_REQUIRED, OPT_FEATURES },
    { "wasm", '\0', OPT_ARG_NONE, OPT_WASM },
    { "triple", '\0', OPT_ARG_REQUIRED, OPT_TRIPLE },
    { "stats", '\0', OPT_ARG_NONE, OPT_STATS },
    { "link-arch", '\0', OPT_ARG_REQUIRED, OPT_LINK_ARCH },
    { "linker", '\0', OPT_ARG_REQUIRED, OPT_LINKER },

    { "verbose", 'V', OPT_ARG_REQUIRED, OPT_VERBOSE },
    { "ir", '\0', OPT_ARG_NONE, OPT_IR },
    { "asm", '\0', OPT_ARG_NONE, OPT_ASM },
    { "llvmir", '\0', OPT_ARG_NONE, OPT_LLVMIR },
    { "trace", 't', OPT_ARG_NONE, OPT_TRACE },
    { "width", 'w', OPT_ARG_REQUIRED, OPT_WIDTH },
    { "immerr", '\0', OPT_ARG_NONE, OPT_IMMERR },
    { "verify", '\0', OPT_ARG_NONE, OPT_VERIFY },
    { "files", '\0', OPT_ARG_NONE, OPT_FILENAMES },
    { "checktree", '\0', OPT_ARG_NONE, OPT_CHECKTREE },
    { "report-trust", '\0', OPT_ARG_NONE, OPT_REPORT_TRUST },
    { "check", '\0', OPT_ARG_NONE, OPT_CHECK },
    { "spans", '\0', OPT_ARG_NONE, OPT_SPANS },
    { "diag-format", '\0', OPT_ARG_REQUIRED, OPT_DIAG_FORMAT },
    { "meta-ir", '\0', OPT_ARG_NONE, OPT_META_IR },
    { "meta-steps", '\0', OPT_ARG_REQUIRED, OPT_META_STEPS },
    { "extfun", '\0', OPT_ARG_NONE, OPT_EXTFUN },
    { "simplebuiltin", '\0', OPT_ARG_NONE, OPT_SIMPLEBUILTIN },
    { "sanitize", '\0', OPT_ARG_REQUIRED, OPT_SANITIZE },
    { "lint-llvm", '\0', OPT_ARG_NONE, OPT_LINT_LLVM },
    { "intrinsic-fallback", '\0', OPT_ARG_NONE, OPT_INTRINSIC_FALLBACK },
    { "await-direct", '\0', OPT_ARG_NONE, OPT_AWAIT_DIRECT },
    { "allmethods", '\0', OPT_ARG_NONE, OPT_ALLMETHODS },
    { "warn-index-star", '\0', OPT_ARG_NONE, OPT_WARN_INDEX_STAR },
    { "warn-unused-var", '\0', OPT_ARG_NONE, OPT_WARN_UNUSED_VAR },
    { "layout", '\0', OPT_ARG_NONE, OPT_LAYOUT },
    { "private-instances", '\0', OPT_ARG_REQUIRED, OPT_PRIVATE_INSTANCES },
    { "no-noalias", '\0', OPT_ARG_NONE, OPT_NO_NOALIAS },
    { "lto", '\0', OPT_ARG_NONE, OPT_LTO },
    { "lto-link", '\0', OPT_ARG_NONE, OPT_LTO_LINK },

    OPT_ARGS_FINISH
};

static void usage()
{
    printf("%s\n%s\n%s\n%s\n%s\n%s", // for complying with -Woverlength-strings
        "cone [OPTIONS] <source_file>\n"
        ,
        "The source directory defaults to the current directory.\n"
        "A <source_file> ending in .conebuild is a build description: it names\n"
        "the package's modules and files, and where each import is found.\n"
        ,
        "Options:\n"
        "  --version, -v   Print the version of the compiler and exit.\n"
        "  --help, -h      Print this help text and exit.\n"
        "  --explain N     Explain the error or warning numbered N and exit.\n"
        "  --debug, -d     Don't optimise the output.\n"
        "  --define, -D    Define a constant, which #defined and #define\n"
        "    =name         answer (1), or with =123 that integer.\n"
        "  --strip, -s     Emit no debug info. A native build otherwise carries\n"
        "                  function names and line tables, release builds too.\n"
        "  --path, -p      Add folders to the package search path.\n"
        "    =path;path    Searched in order, before the packages folder.\n"
        "                  The packages folder, which holds core and stdio,\n"
        "                  is CONE_PACKAGES, else the nearest one at or\n"
        "                  above conec's own folder, else the one built in.\n"
        "  --output, -o    Write output to this directory.\n"
        "    =path         Defaults to the current directory.\n"
        "  --library, -l   Compile a library: position independent, exporting\n"
        "                  its public definitions. An 'output' line overrides it.\n"
        "  --emit-include  Write the package's include file, <package>.cone, to\n"
        "                  the output directory, as 'output: library' does.\n"
        "  --runtimebc     Compile with the LLVM bitcode file for the runtime.\n"
        "  --wasm          Compile for WebAssembly target.\n"
        "  --pic           Compile using position independent code (the default on Linux).\n"
        "  --nopic         Don't compile using position independent code, on Linux too.\n"
        "  --docs, -g      Parse only, then print the package's documentation ('///' and\n"
        "                  '//!' comments, every item) as JSON to stdout.\n"
        "  --docs-public   The same, with public items only.\n"
        ,
        "Rarely needed options:\n"
        "  --safe          Allow only the listed packages to use C FFI.\n"
        "    =package      With no packages listed, only builtin is allowed.\n"
        "  --cpu           Set the target CPU.\n"
        "    =name         Default is generic, the portable baseline;\n"
        "                  native is this machine's CPU and its features.\n"
        "  --features      CPU features to enable or disable.\n"
        "    =+this,-that  Use + to enable, - to disable.\n"
        "                  Defaults to the CPU's own.\n"
        "  --triple        Set the target triple.\n"
        "    =name         Defaults to the host triple. A SPIR-V triple\n"
        "                  (spirv64-unknown-unknown, spirv1.6-unknown-vulkan1.3)\n"
        "                  writes a SPIR-V module, <name>.spv.\n"
        "  --stats        Print some compiler stats.\n"
        "  --link-arch     Set the linking architecture.\n"
        "    =name         Default is the host architecture.\n"
        "  --linker        Set the linker command to use.\n"
        "    =name         Default is the compiler.\n"
        ,
        "Debugging options:\n"
        "  --verbose, -V   Verbosity level.\n"
        "    =0            Only print errors.\n"
        "    =1            Print info on compiler stages.\n"
        "    =2            More detailed compilation information.\n"
        "    =3            External tool command lines.\n"
        "    =4            Very low-level detail.\n"
        "  --ir            Output an IR tree for the whole program.\n"
        "  --asm           Output an assembly file.\n"
        "  --llvmir        Output an LLVM IR file.\n"
        "  --sanitize      Check this compile's loads and stores with a sanitizer.\n"
        "    =address|thread|leak   leak checks none: it looks for lost blocks at exit.\n"
        "                  The link needs the matching -fsanitize (congo adds it).\n"
        "  --diag-format   How diagnostics are written to stderr.\n"
        "    =text|json    text is the default; json is one JSON record per line.\n"
        "  --trace, -t     Enable parse trace.\n"
        "  --width, -w     Width to target when printing the IR.\n"
        "    =columns      Defaults to the terminal width.\n"
        "  --immerr        Report errors immediately rather than deferring.\n"
        "  --checktree     Verify IR well-formedness.\n"
        "  --check         Report every error a compile would, and write nothing:\n"
        "                  analyse, generate in memory and verify, stop before\n"
        "                  optimising and emitting. Linking is not covered.\n"
        "  --report-trust  After type checking, list the unconstrained operations; generates no code.\n"
        "  --spans         Print where each of the root module's declarations\n"
        "                  and each of its types' members starts and ends.\n"
        "  --meta-ir       Write <name>.meta: each '#each' with the IR of every\n"
        "                  pass the parser made of it.\n"
        "  --meta-steps    The passes one outermost '#each' may run, those of\n"
        "    =count        the '#each's inside it counted. Default 10000.\n"
        "  --verify        Verify LLVM IR.\n"
        "  --extfun        Set function default linkage to external.\n"
        "  --simplebuiltin Use a minimal builtin package.\n"
        "  --files         Print source file names as each is processed.\n"
        "  --lint-llvm     Run the LLVM linting pass on generated IR.\n"
        "  --intrinsic-fallback\n"
        "                  Use every intrinsic's Cone fallback body where it\n"
        "                  has one, in place of the compiler's own lowering.\n"
        "  --allmethods    Make and check every method of every generic type's\n"
        "                  instance, whether or not anything refers to it.\n"
        "  --await-direct  Test only: split each actor message holding an\n"
        "                  'await', each seam handing its record straight to\n"
        "                  its second half, the awaited value as the result.\n"
        "  --warn-index-star\n"
        "                  Warn at each '*x[i]' over an index through a type's\n"
        "                  '[]', the spelling indexing as a place retires.\n"
        "  --warn-unused-var\n"
        "                  Warn at each local 'let' or 'var' that nothing reads\n"
        "                  (a name starting with '_' is exempt).\n"
        "  --layout        Print each struct and enum's size, alignment, field\n"
        "                  offsets and padding bytes (a type padded by a quarter\n"
        "                  of its size or more is marked PADDED), and change nothing.\n"
        "  --private-instances=n\n"
        "                  A release program (not a library) keeps to itself each\n"
        "                  generic instance function, so it can be inlined or\n"
        "                  specialised; with n, only those of at most n\n"
        "                  unoptimised LLVM instructions, and larger ones stay\n"
        "                  shared, one copy per program. 0 shares them all.\n"
        "  --no-noalias    Attach no 'noalias' to a unique or immutable borrow\n"
        "                  parameter (also set by CONE_NO_NOALIAS in the\n"
        "                  environment): the way to bisect a suspected miscompile.\n"
        "  --lto           A release compile of a native module writes <name>.bc,\n"
        "                  LLVM bitcode with a ThinLTO summary, in place of an\n"
        "                  object; --lto-link then makes the objects.\n"
        "  --lto-link      Not a compile: ThinLTO-links the bitcode files named\n"
        "                  (after the options) and writes <output>/<i>.obj for the\n"
        "                  i-th, keeping 'main' and what the modules call across\n"
        "                  one another. Takes --cpu, --features, --pic and --nopic\n"
        "                  as a compile does.\n"
        ,
        "" // "Runtime options for Cone programs (not for use with Cone compiler):\n"
    );
}

// The packages folder when neither the environment nor the executable's place
// names one. The CMake build compiles in the repository's own 'packages' folder;
// a build that defines nothing looks in 'packages' under the current directory
#ifndef CONE_PACKAGES_DIR
#define CONE_PACKAGES_DIR "packages/"
#endif

// Append semicolon-separated folders to package_search_paths, each given its
// trailing slash. An empty segment names no folder and is skipped
void coneOptPath(char *path, ConeOptions *opt) {
    int nbrOld = 0;
    if (opt->package_search_paths)
        while (opt->package_search_paths[nbrOld])
            ++nbrOld;
    int nbrNew = 1;
    for (char *pathp = path; *pathp; ++pathp) {
        if (*pathp == ';')
            ++nbrNew;
    }
    char **paths = (char **)memAllocBlk((nbrOld + nbrNew + 1) * sizeof(char*));
    char **nextPath = paths;
    for (int i = 0; i < nbrOld; ++i)
        *nextPath++ = opt->package_search_paths[i];

    // Split paths by semi-colon
    char *pathp = path;
    while (*pathp) {
        char *startp = pathp;
        while (*pathp && *pathp != ';')
            ++pathp;
        size_t foldersz = pathp - startp;
        if (*pathp == ';')
            ++pathp;
        if (foldersz == 0)
            continue;
        char *folder = (char*)memAllocBlk(foldersz + 2);
        memmove(folder, startp, foldersz);
        folder[foldersz] = 0;
        if (folder[foldersz - 1] != '/' && folder[foldersz - 1] != '\\')
            strcat(folder, "/");
        *nextPath++ = folder;
    }
    *nextPath = NULL;
    opt->package_search_paths = paths;
}

// The packages folder that travels with conec: the nearest 'packages' folder
// holding core (packages/core/src/core.cone, or packages/core/core.cone) in the
// executable's own folder or any folder above it. That one rule finds the
// repository's folder from a build tree (build/x64-release/conec.exe) and an
// installed one from either <prefix>/conec.exe or <prefix>/bin/conec.exe.
// Requiring core, not just the name, keeps an unrelated 'packages' folder on
// the way up from being taken
static char *coneOptExePackages() {
    char *folder = fileExeFolder();
    if (folder == NULL)
        return NULL;
    size_t len = strlen(folder);
    char *candidate = (char*)memAllocBlk(len + sizeof("packages/core/src/"));
    while (1) {
        memcpy(candidate, folder, len);
        strcpy(candidate + len, "packages/core/src/");
        int found = fileDesignatedFile(candidate, "core") != NULL;
        strcpy(candidate + len, "packages/core/");
        if (found || fileDesignatedFile(candidate, "core")) {
            candidate[len + sizeof("packages/") - 1] = '\0';
            return candidate;
        }
        // Up one folder: drop the last segment and keep its trailing slash
        if (len < 2)
            return NULL;
        size_t up = len - 1;
        while (up > 0 && folder[up - 1] != '/')
            --up;
        if (up == 0 || up == len)
            return NULL;
        len = up;
    }
}

// The package search path ends at the packages folder, where core and stdio are:
// the one CONE_PACKAGES names, else the one found beside the executable, else
// the one the build compiled in. A '--path' folder comes before it, so a package
// there is found first
static void coneOptPackages(ConeOptions *opt) {
    char *packages = getenv("CONE_PACKAGES");
    if (packages && *packages) {
        coneOptPath(packages, opt);
        return;
    }
    char *beside = coneOptExePackages();
    coneOptPath(beside ? beside : CONE_PACKAGES_DIR, opt);
}

// TEMPORARY, a provisional mechanism whose final design is open: '-D NAME'
// defines NAME as 1, and '-D NAME=123' as that integer (decimal, or 0x hex,
// optionally negative), C's convention. A name given twice takes the last.
// Answers 0, having said why, for a name that is not an identifier or a value
// that is not an integer
static int coneOptDefine(char *arg, ConeOptions *opt) {
    char *eq = strchr(arg, '=');
    size_t namelen = eq ? (size_t)(eq - arg) : strlen(arg);
    int isname = namelen > 0 && !(arg[0] >= '0' && arg[0] <= '9');
    for (size_t i = 0; isname && i < namelen; ++i) {
        char c = arg[i];
        isname = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    }
    if (!isname) {
        printf("-D needs a name made of letters, digits and '_', optionally '=' and an integer: %s\n", arg);
        return 0;
    }
    int64_t value = 1;
    if (eq) {
        char *end;
        errno = 0;
        value = (int64_t)strtoll(eq + 1, &end, 0);
        if (eq[1] == '\0' || *end != '\0' || errno == ERANGE) {
            printf("-D %.*s takes an integer from -2^63 to 2^63-1 after '=': %s\n", (int)namelen, arg, eq + 1);
            return 0;
        }
    }
    char *name = memAllocStr(arg, namelen);
    name[namelen] = '\0';
    for (int i = 0; i < opt->ndefines; ++i) {
        if (strcmp(opt->defines[i].name, name) == 0) {
            opt->defines[i].value = value;
            return 1;
        }
    }
    ConeDefine *defines = (ConeDefine *)memAllocBlk((opt->ndefines + 1) * sizeof(ConeDefine));
    if (opt->ndefines)
        memcpy(defines, opt->defines, opt->ndefines * sizeof(ConeDefine));
    defines[opt->ndefines].name = name;
    defines[opt->ndefines].value = value;
    opt->defines = defines;
    ++opt->ndefines;
    return 1;
}

int coneOptSet(ConeOptions *opt, int *argc, char **argv) {
    opt_state_t s;
    int id;
    int ok = 1;
    int print_usage = 0;
    int i;

    memset(opt, 0, sizeof(ConeOptions));
    opt->verbosity = 0;
    // options->limit = PASS_ALL;
    // options->check.errors = errors_alloc();

    optInit(args, &s, argc, argv);
#if CONE_DEFAULT_PIC
    opt.pic = 1;
#endif
    opt->release = 1;
    opt->privateinst = DefaultPrivateInstances;
    opt->meta_steps = 10000;
    opt->package_search_paths = NULL;
    {
        char *nn = getenv("CONE_NO_NOALIAS");
        if (nn && *nn && strcmp(nn, "0") != 0)
            opt->no_noalias = 1;
    }

    while ((id = optNext(&s)) != -1) {
        switch (id) {
        case OPT_VERSION:
            printf("%s\n", CONE_RELEASE);
            return 0;

        case OPT_HELP:
            usage();
            return 0;

        case OPT_EXPLAIN: {
            char *end;
            long code = strtol(s.arg_val, &end, 10);
            if (*s.arg_val == '\0' || *end != '\0') {
                printf("--explain takes the number of an error or warning, such as 1013: %s\n", s.arg_val);
                return -1;
            }
            return explainPrint((int)code) == 0 ? 0 : -1;
        }

        case OPT_DEBUG: opt->release = 0; break;
        case OPT_STRIP: opt->strip_debug = 1; break;
        case OPT_OUTPUT: opt->output = s.arg_val; break;
        case OPT_LIBRARY: opt->library = 1; break;
        case OPT_RUNTIMEBC: opt->runtimebc = 1; break;
        case OPT_PIC: opt->pic = 1; opt->nopic = 0; break;
        case OPT_NOPIC: opt->pic = 0; opt->nopic = 1; break;
        case OPT_DOCS:
        {
            opt->docs = 1;
            opt->print_docs = 1;
            opt->docs_private = 1;
        }
        break;
        case OPT_DOCS_PUBLIC:
        {
            opt->docs = 1;
            opt->print_docs = 1;
            opt->docs_private = 0;
        }
        break;
        case OPT_BUILDFLAG:
            if (!coneOptDefine(s.arg_val, opt))
                ok = 0;
            break;
        case OPT_PATHS:
            coneOptPath(s.arg_val, opt);
            break;
        case OPT_SAFE:
            //if (!package_add_safe(s.arg_val, &opt))
            //    ok = false;
            break;
        case OPT_WASM: opt->wasm = 1; opt->triple = "wasm32-unknown-unknown-wasm"; break;

        case OPT_CPU: opt->cpu = s.arg_val; break;
        case OPT_FEATURES: opt->features = s.arg_val; break;
        case OPT_TRIPLE: opt->triple = s.arg_val; break;
        case OPT_STATS: opt->print_stats = 1; break;
        case OPT_LINK_ARCH: opt->link_arch = s.arg_val; break;
        case OPT_LINKER: opt->linker = s.arg_val; break;

        case OPT_IR: opt->print_ir = 1; break;
        case OPT_ASM: opt->print_asm = 1; break;
        case OPT_LLVMIR: opt->print_llvmir = 1; break;
        case OPT_TRACE: opt->parse_trace = 1; break;
        case OPT_WIDTH: opt->ir_print_width = atoi(s.arg_val); break;
            // case OPT_IMMERR: errors_set_immediate(opt.check.errors, 1); break;
        case OPT_VERIFY: opt->verify = 1; break;
        case OPT_EXTFUN: opt->extfun = 1; break;
        case OPT_SIMPLEBUILTIN: opt->simple_builtin = 1; break;
        case OPT_SANITIZE:
            if (strcmp(s.arg_val, "address") == 0 || strcmp(s.arg_val, "thread") == 0 || strcmp(s.arg_val, "leak") == 0)
                opt->sanitize = s.arg_val;
            else {
                printf("--sanitize takes address, thread or leak: %s\n", s.arg_val);
                ok = 0;
            }
            break;
        case OPT_FILENAMES: opt->print_filenames = 1; break;
        case OPT_CHECKTREE: opt->check_tree = 1; break;
        case OPT_REPORT_TRUST: opt->report_trust = 1; break;
        case OPT_CHECK: opt->check = 1; opt->verify = 1; break;
        case OPT_SPANS: opt->print_spans = 1; break;
        case OPT_DIAG_FORMAT:
            if (strcmp(s.arg_val, "json") == 0)
                errorDiagBegin();
            else if (strcmp(s.arg_val, "text") != 0) {
                printf("--diag-format takes text or json: %s\n", s.arg_val);
                ok = 0;
            }
            break;
        case OPT_META_IR: opt->print_meta = 1; break;
        case OPT_META_STEPS:
            opt->meta_steps = atoi(s.arg_val);
            if (opt->meta_steps < 1)
                ok = 0;
            break;
        case OPT_EMIT_INCLUDE: opt->emit_include = 1; break;
        case OPT_LINT_LLVM: opt->lint_llvm = 1; break;
        case OPT_INTRINSIC_FALLBACK: opt->intrinsic_fallback = 1; break;
        case OPT_AWAIT_DIRECT: opt->await_direct = 1; break;
        case OPT_ALLMETHODS: opt->allmethods = 1; break;
        case OPT_WARN_INDEX_STAR: opt->warn_index_star = 1; break;
        case OPT_WARN_UNUSED_VAR: opt->warn_unused_var = 1; break;
        case OPT_LAYOUT: opt->layout = 1; break;
        case OPT_PRIVATE_INSTANCES:
            opt->privateinst = atoi(s.arg_val);
            if (opt->privateinst < 0)
                ok = 0;
            break;
        case OPT_NO_NOALIAS: opt->no_noalias = 1; break;
        case OPT_LTO: opt->lto = 1; break;
        case OPT_LTO_LINK: opt->ltolink = 1; break;

        case OPT_VERBOSE:
        {
            int v = atoi(s.arg_val);
            if (v >= 0 && v <= 4)
                opt->verbosity = v;
            else
                ok = 0;
        }
        break;

        default: usage(); return -1;
        }
    }

    for (i = 1; i < *argc; i++) {
        if (argv[i][0] == '-') {
            printf("Unrecognised option: %s\n", argv[i]);
            ok = 0;
            print_usage = 1;
        }
    }

    if (!ok) {
        // errors_print(opt.check.errors);
        if (print_usage)
            usage();
        return -1;
    }
    coneOptPackages(opt);
    return 1;
}
