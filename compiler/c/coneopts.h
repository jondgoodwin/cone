/** Cone compiler options
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef coneopts_h
#define coneopts_h

#include <stdint.h>
#include <stddef.h>

// A constant named on the command line, '-D NAME' (1) or '-D NAME=123', which
// '#defined' and '#define' answer (parser/parsemeta.c)
typedef struct ConeDefine {
    char *name;
    int64_t value;
} ConeDefine;

// The size gate's default, for --private-instances: no limit
#define DefaultPrivateInstances 0x7fffffff

// Compiler options
typedef struct ConeOptions {

    char **package_search_paths;
    char **safe_packages;
    // magic_package_t* magic_packages;

    char* srcpath;    // Full path
    char* srcname;    // Just the filename

    char* output;
    char* link_arch;
    char* linker;

    char* triple;
    char* cpu;
    char* features;

    //typecheck_t check;

    void* data; // User-defined data for unit test callbacks

    ConeDefine *defines;    // TEMPORARY: each '-D', in the order given
    int ndefines;

    int ptrsize;    // Size of a pointer (in bits)

    // Boolean flags
    int wasm;        // 1=WebAssembly
    int gpu;         // 1=a GPU target, a SPIR-V triple (genSetup decides it)
    int vulkan;      // 1=SPIR-V's Vulkan form, the one with compute entry points (genSetup decides it)
    int release;    // 0=debug (no optimizations). 1=release (default)
    int library;    // 1=generate a C-API compatible static library
    int privateinst; // A release program's generic instance function up to this size (LLVM instructions, before optimisation) is its own, not shared; 0=none (genlFn)
    int described;  // 1=a build description names the package: one object of several linked together
    int runtimebc;    // Compile with the LLVM bitcode file for the runtime
    int pic;        // Compile using position independent code
    int nopic;      // --nopic was given: not position independent even on Linux, where it is the default
    int print_stats;    // Print some compiler statistics
    int verify;        // Verify LLVM IR
    int extfun;        // Set function default linkage to external
    int simple_builtin;    // Use a minimal builtin package
    int strip_debug;    // --strip: no debug info, in a release build or a debug one
    int debuginfo;      // 1=emit debug info: function entries and line locations (genSetup decides it)
    int print_filenames;    // Print source file names as each is processed
    int print_ir;        // Print out IR
    int print_asm;        // Print out assembly file
    int print_llvmir;    // Print out LLVM IR
    char* sanitize;      // --sanitize=address|thread|leak: the sanitizer every defined function is marked for and (but for leak) checked by, or NULL
    int check_tree;        // Verify IR well-formedness
    int check;             // Report a compile's errors and write nothing (--check)
    int report_trust;      // List the unconstrained operations after type checking, generating nothing
    int print_docs;        // Parse only, then print the package's documentation as JSON (dclDocsPrint)
    int print_spans;      // Print the root module's declaration spans after parse
    int print_meta;        // --meta-ir: write the passes of each '#each' as the parser expanded them
    int meta_steps;        // --meta-steps: the passes one outermost '#each' may run, with those of the '#each's inside it
    int emit_include;      // Write the package's include file, as a library compile does
    int lint_llvm;        // Run the LLVM linting pass on generated IR
    int intrinsic_fallback; // Use each intrinsic's Cone fallback body wherever it has one
    int lto;             // --lto: a release native compile writes ThinLTO bitcode (<name>.bc) in place of an object
    int ltolink;         // --lto-link: no compile; the bitcode files named link into one object each (genlLtoLink)
    int no_noalias;      // --no-noalias, or CONE_NO_NOALIAS set: no 'noalias' on a unique or immutable borrow parameter
    int warn_index_star; // Warn at each '*x[i]' over a type's index place (WarnIndexStar)
    int layout;          // --layout: print each struct and enum's size, alignment, field offsets and padding after generation (genlLayoutReport)
    int warn_unused_var; // Warn at each local 'let' or 'var' nothing reads (WarnUnusedVar)
    int await_direct;    // Test only: split each message's seams, each record handed straight to its second half
    int allmethods;      // --allmethods: every method of every generic type's instance is made (ir/stmt/fnbody.h)
    int docs;            // Generate code documentation
    int docs_private;    // Generate code docs for private
    int verbosity;       // 0 - 4 (0 = default)

    // verbosity_level verbosity;

    size_t ir_print_width;
    int allow_test_symbols;
    int parse_trace;
} ConeOptions;

int coneOptSet(ConeOptions *opt, int *argc, char **argv);

#endif
