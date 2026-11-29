/** Intermediate Representation (IR) structures and macros
*
* The IR, together with the name table, is the skeleton of the compiler.
* It connects together every stage:
*
* - The parser transforms programs into IR
* - The semantic analysis walks the IR nodes over multiple passes
* - Macro and template expansion happens via IR cloning
* - Generation transforms IR into LLVM IR
*
* The IR is comprised of heterogeneous nodes that share common INodeHdr info.
* In some cases, it is possible for several distinct node types to share an 
* identical data structure (e.g., statement expression and return).
*
* This include file will pull in the include files for all node types, including types.
* It also defines the structures needed for semantic analysis passes.
*
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef ir_h
#define ir_h

#include <llvm-c/Core.h>

#include <stdint.h>

#include "../shared/memory.h"
#include "nodes.h"
#include "nodelist.h"
#include "namespace.h"
typedef struct Name Name;        // ../nametbl.h
typedef struct Lexer Lexer;        // ../../parser/lexer.h
typedef struct NameResState NameResState;
typedef struct TypeCheckState TypeCheckState;
typedef struct VarDclExtend VarDclExtend;  // stmt/vardcl.h
typedef struct GenericInfo GenericInfo;
typedef struct DclInfo DclInfo;          // dclinfo.h
typedef struct DclSpans DclSpans;        // dclspan.h

// Interfaces & headers shared across nodes
#include "inode.h"
#include "name.h"
#include "dclinfo.h"
#include "dclspan.h"
#include "itype.h"
#include "iexp.h"
#include "instype.h"
#include "clone.h"
#include "flow.h"

// These includes are needed by all node handling
#include "../parser/lexer.h"
#include "../shared/error.h"
#include "nametbl.h"
#include "typetbl.h"
#include "../shared/memory.h"

#include "types/ttuple.h"
#include "types/permission.h"
#include "types/enum.h"
#include "types/lifetime.h"
#include "types/fnsig.h"
#include "types/number.h"
#include "types/reference.h"
#include "types/arrayref.h"
#include "types/pointer.h"
#include "types/struct.h"
#include "types/region.h"
#include "types/array.h"
#include "types/void.h"

#include "exp/block.h"
#include "stmt/module.h"
#include "stmt/modtrait.h"
#include "stmt/break.h"
#include "stmt/continue.h"
#include "stmt/fielddcl.h"
#include "stmt/aliasdcl.h"
#include "stmt/fndcl.h"
#include "stmt/return.h"
#include "stmt/import.h"
#include "stmt/intrinsic.h"
#include "stmt/swap.h"
#include "stmt/const.h"
#include "stmt/vardcl.h"
#include "stmt/fnbody.h"
#include "stmt/fold.h"
#include "types/actor.h"

#include "exp/borrow.h"
#include "exp/allocate.h"
#include "exp/assign.h"
#include "exp/cast.h"
#include "exp/deref.h"
#include "exp/nameuse.h"
#include "exp/fncall.h"
#include "exp/if.h"
#include "exp/literal.h"
#include "exp/namedval.h"
#include "exp/contents.h"
#include "exp/debugfn.h"
#include "exp/each.h"
#include "exp/pareach.h"
#include "exp/propagate.h"
#include "exp/discard.h"
#include "exp/arraylit.h"
#include "exp/typelit.h"
#include "exp/logic.h"
#include "exp/narrow.h"
#include "exp/sizeof.h"
#include "exp/vtuple.h"
#include "exp/await.h"
#include "exp/yield.h"
#include "exp/destruct.h"
#include "exp/closure.h"
#include "types/vector.h"

#include "export.h"
#include "byvalue.h"

#include "meta/genvardcl.h"
#include "meta/macro.h"
#include "meta/generic.h"
#include "meta/fields.h"

#include "stmt/program.h"

// Inline tests that read the node types above
#include "flowgate.h"

// The path walk, which follows each path, and its two clients: borrow freezing
// and drop flags
#include "flowpath.h"
#include "flowloan.h"
#include "flowdrop.h"

// Which types the loan walk takes to change shape, read from their methods
#include "shapeinfer.h"

// Whether a call could reshape what a shape-changing borrow points into
#include "reshape.h"

#include "../corelib/corelib.h"

#define TypeCheckLoopMax 256
#define TypeCheckBlockMax 1024

// A state apiece, because the two walks are disjoint.
//
// No function takes both: measured over the corpus, 37 take the name
// resolution state and 66 the type check state, and neither walk ever enters
// the other. Two structs keep that a compile error rather than a convention --
// a name resolution function cannot reach 'fn', and a type check function
// cannot reach 'mod' or 'loopblock', because the field is not there.
//
// A declaration that changes any of these saves and restores it, because
// analysis of one declaration nests inside another's. See compiler/c/doc/phases/type-check.md.

// Context used for the name resolution pass
typedef struct NameResState {
    ModuleNode *mod;        // Current module
    INode *typenode;        // Current type (e.g., struct)
    BlockNode *loopblock;   // Most current loop block (or NULL)
    BlockNode *outerloop;   // The loop around the innermost loop (or NULL): where the 'else' of
                            // the innermost loop is read from, as it is written after that loop
    INode *macromethod;     // The macro method whose body is being resolved (or NULL)
    INode *expander;        // The declaration whose body is being resolved, when an
                            // importer expands that body in its own object (or NULL)
    INode *sigfn;           // The function whose signature is being resolved (or NULL):
                            // a parameter's default value is evaluated where the function
                            // is called, an importer included, so it is expanded there
    uint16_t scope;         // The current block scope (0=global, 1=fnsig, 2+=blocks)
    struct ClosureNode *closure;  // The innermost closure literal whose body is being resolved (or NULL)
    Name *declaring;        // The name of the local whose initializer is being resolved (or NULL)
} NameResState;

// Context used for the type check pass
typedef struct TypeCheckState {
    INode *typenode;        // Current type (e.g., struct)
    FnDclNode *fn;          // The function and its signature/block (for returned processing)
    uint16_t scope;         // The current block scope (0=global, 1=fnsig, 2+=blocks)
    VarDclExtend *extend;   // The block statement declaring a local, while it is checked, else NULL
} TypeCheckState;

#endif
