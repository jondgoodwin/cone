/** Error handling
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef error_h
#define error_h

#include <stddef.h>
#include <stdint.h>

typedef struct INode INode;    // ../ast/ast.h

// Exit error codes
//
// Every value is explicit. These numbers are a published interface: the test
// suite's scenarios name them symbolically but match the compiler's output on
// the number, so an inserted code that renumbered everything below it would
// silently invalidate every expectation at once. Add new codes at the end of
// their block with the next free number. Never renumber an existing one.
enum ErrorCode {
    // Terminating errors
    ExitSuccess = 0,
    ExitError = 1,    // Program fails to compile due to caught errors
    ExitNF = 2,        // Could not find specified source files
    ExitMem = 3,    // Out of memory
    ExitOpts = 4,    // Invalid compiler options
    // 5 was ExitIndent, the lexer's block-stack overflow; there is no block stack
    // Unrecoverable internal failure: code generation could not proceed, or a
    // compiler invariant did not hold. Both mean the compiler has nothing
    // further it can honestly say about this source, so both stop here rather
    // than accumulate. See errorUnreachable.
    ExitGen = 6,

    // Non-terminating errors
    ErrorCode = 1000,
    ErrorBadTok = 1001,    // Bad character starting an unknown token
    ErrorGenErr = 1002,    // Failure to perform generation activity
    ErrorNoSemi = 1003,    // Missing semicolon
    ErrorNoLCurly = 1004,  // Missing left curly brace
    ErrorNoRCurly = 1005,    // Missing right curly brace
    ErrorBadTerm = 1006,   // Invalid term - something other than var, lit, etc.
    ErrorBadGloStmt = 1007, // Invalid global area type, var or function statement
    // 1008 was ErrorDupImpl; a second implementation of a name is ErrorDupName
    ErrorNoLParen = 1009,  // Expected left parenthesis not found
    ErrorNoRParen = 1010,    // Expected right parenthesis not found
    ErrorDupName = 1011,    // Duplicate name declaration
    ErrorNoName = 1012,    // Name is required but not provided
    ErrorInvType = 1013,    // Types do not match correctly
    ErrorNoIdent = 1014,    // Identifier expected but not provided
    ErrorNotLit = 1015,    // Value can only be a literal
    ErrorBadLval = 1016,    // Expression is not an lval
    ErrorNoMut = 1017,        // Mutation is not allowed
    // 1018 was ErrorNotFn; calling a non-callable value is ErrorNoMbr on '()'
    ErrorUnkName = 1019,    // Unknown name (no declaration exists)
    ErrorNoType = 1020,    // No type specified (or inferrable); in the parser, a type the grammar requires left out
    ErrorNoInit = 1021,    // Parm didn't specify required default value
    ErrorFewArgs = 1022,    // Too few arguments specified
    ErrorManyArgs = 1023,    // Too many arguments specified
    ErrorNoMbr = 1024,        // Method/field not specified
    ErrorNoMeth = 1025,    // No such method defined by the object's type
    ErrorRetNotLast = 1026, // Return was found not at the end of the block
    ErrorNoRet = 1027,        // Return value expected but not given
    ErrorNoElse = 1028,    // 'if' used as a value has no 'else' (or exhaustive matches)
    ErrorNoLoop = 1029,    // 'break' or 'continue' allowed only in while/each loop
    // 1030 was ErrorNoVtype; a node left with no type is ErrorBadTree (--checktree)
    ErrorNotPtr = 1031,    // Not a pointer
    // 1032 was ErrorNotLval, 1033 ErrorAddr; both conditions are ErrorBadLval
    ErrorBadPerm = 1034,    // Permission not allowed
    // 1035 was ErrorNoFlds; a type with no such field is ErrorNoMbr
    ErrorBadAlloc = 1036,  // Region cannot allocate: missing or ill-formed alloc method
    // 1037 was ErrorNoDbl, for a missing '::'; the language has no '::'
    ErrorNoVar = 1038,        // Missing variable name
    ErrorNoEof = 1039,        // Missing end-of-file
    ErrorNoImpl = 1040,    // Function must be implemented
    ErrorBadImpl = 1041,    // Function must not be implemented
    ErrorNotPublic = 1042, // Private name accessed from outside what may see it
    ErrorBadMeth = 1043,   // Methods/fields not supported
    ErrorNotTyped = 1044,  // Expected a value that has a type
    ErrorBadIndex = 1045,  // Bad index/slice on array/ref
    ErrorRefIndexAlone = 1550, // A type declaring `&[]` (the mutable borrow of an element, Rust's `IndexMut`) and no `[]` (its read, `Index`): `x[i]` read and `&x[i]` call `[]`. Pointed at the `&[]`
    ErrorBadArray = 1046,  // Bad array
    // 1047 was ErrorBadSlice; borrowing a slice of a non-array is a one-element
    // slice by design (borrow.c), so there is no bad-slice-type condition
    ErrorMove = 1048,      // Move error of some kind
    // 1049 was ErrorRecurse; a type reached mid-layout has no size, which is
    // ErrorNoSize, and recursion through a reference is legal
    ErrorBadStmt = 1050,   // Bad statement
    ErrorBadElems = 1051,  // Inconsistent tuple elements

    // Overloaded function/method declaration and selection
    ErrorBadOverload = 1052,    // Malformed 'overload' declaration
    ErrorGenericOverload = 1053,// Generic function declares an overload name but a type parameter of it is not bound to a function signature
    ErrorOverloadClash = 1054,  // Overload name is already bound to a different kind of declaration
    ErrorDupOverload = 1055,    // Two candidates accept the same parameter signature
    ErrorNoCandidate = 1056,    // No overloaded candidate accepts the call's arguments
    ErrorAmbigCandidate = 1057, // More than one overloaded candidate accepts the call's arguments
    ErrorOverloadUse = 1058,    // Overload name used somewhere other than a call's callee
    ErrorPrivOverload = 1076,   // A private candidate may not join a public overload name

    // 1059 was ErrorBadFill and 1060 ErrorFillCount, the fill literal '[n; x]' repeating a move value or a counted
    // reference; an array's contents evaluate the value for each element, under the move rule (ErrorFillLiteral)

    // Generics
    ErrorNoGenParms = 1061,     // Type parameter list declares no parameters
    ErrorGenParmConstr = 1086,  // A parameter's annotation that is not built: on a generic's, one naming no trait (a value or kind parameter, or a generic trait given no type arguments); on a generic module's, any; on a macro's type parameter, any; and a macro's value parameter typed by a trait (`[a: Ordered]`), whose meaning waits for generics as a constraint's does
    ErrorMacroParmType = 1533,  // A macro's value parameter written without a type (`macro twice[a]`): a macro parameter is always typed, `a: T` or `a: lazy T`. Only `self`, first in a macro declared in a type, is written bare. Pointed at the parameter
    ErrorMacroSelfType = 1534,  // A macro method's `self` written with a type or `lazy` (`macro m[self: &Point]`): `self` is the receiver expression as it is, so it takes neither. Pointed at the type
    ErrorMacroTypeArgs = 1535,  // A macro use giving type arguments to a macro that declares none (`m[i32](x)`). Pointed at the use
    ErrorMacroParmAssign = 1538, // A macro's body changing a plain (not `lazy`) parameter: assigning to it or to a part of it, swapping it, or borrowing it mutably. A plain parameter is evaluated once, bound as a `let`, so an argument the macro assigns to must be `lazy`. Reported where the macro is declared when its body says so with no type in question (the parameter itself, or a part of it reached through no reference), else where it is used; pointed at the change in the body
    ErrorMacroArgType = 1548,   // A macro's argument whose type does not fit its parameter's (`m("x")` for `macro m[a: lazy i64]`): a `lazy` one checked when the macro is expanded, before it is substituted, and a plain one as its binding. Pointed at the argument, naming the parameter
    ErrorMacroLazyInfer = 1549, // A macro use leaving off a type parameter that only a `lazy` argument whose type is a closure's (or an instance made with one) could fix (`callIt(fn (y: i64) i64 {y})` for `macro callIt[F][f: lazy F]`): a lazy argument is checked as a copy, and a copy's closure is its own. Pointed at the use; the remedy is to write the type arguments, `m[T](...)`, or make the parameter plain
    ErrorAssocUnsaid = 1546,    // A trait with an associated type named where no type says what it is: a virtual reference to it (`&<Iterable[i64]`, `Uni[Iterable[i64]]`), which is not built yet, or any other place but a bound or an 'is' entry, where the type meeting it says it. Pointed at the trait's instance
    ErrorAssocEquality = 1547,  // An associated type's equality (`Iterable[i64, Cursor = u8]`) written where it is not a constraint's trait: a type, an alias, an 'is' entry or a virtual reference, none of which takes one yet. Pointed at the equality

    // Iteration
    ErrorNotIterable = 1062,    // Value cannot be iterated over by 'each'

    // IR well-formedness (--checktree). A compiler defect, not a bad program
    ErrorBadTree = 1063,        // A node was left with no type or no body

    // Lifetimes
    ErrorEscape = 1064,         // A borrowed reference would outlive what it borrows from
    ErrorCallEscape = 1085,     // A call could store a borrowed-reference argument where it would outlive what it points at
    ErrorFrozen = 1168,         // A borrowed source read, changed, moved, borrowed or ended while a borrow of it that forbids that is still to be used

    // Words and spellings held for language features not yet implemented
    ErrorReserved = 1065,       // A reserved word used as an identifier; '?.'; a '#' word

    // Reinterpretation, checked where the size is known
    ErrorRecastSize = 1066,     // 'as' onto a struct whose size differs from the source's

    // Generic and macro expansion
    ErrorInstDepth = 1067,      // Expansion nested deeper than the compiler will follow

    // Demand-driven analysis
    ErrorCircular = 1068,       // A declaration whose type comes from a value that names it back,
                                // a constant whose value reaches itself through named constants,
                                // or two types that each extend or name the other in an 'is'

    // Layout
    ErrorNoSize = 1069,         // A value whose type cannot report a size, an open trait stored over whole among them

    // Argument lists, split out of ErrorManyArgs, which now means only that a
    // call passed more arguments than the declaration accepts
    ErrorArgCount = 1070,       // An instantiation's argument count is not its parameter count
    ErrorNotType = 1071,        // A name where a type must be that names no type: a generic argument, a pattern naming a value, a module or module trait
    ErrorNoArgs = 1072,         // A generic or macro with parameters was named without arguments
    ErrorFldArgs = 1073,        // Arguments given to a field access, which accepts none
    ErrorNamedArg = 1165,       // A 'name: value' argument anywhere but a type literal: a call, an index or a macro use

    // Reference types
    ErrorNoRefType = 1074,      // A reference type did not name what it refers to
    ErrorInlineRef = 1083,      // A borrow of an inline function or an intrinsic, which has no code of its own to point at
    ErrorNoRead = 1084,         // A read through a reference whose permission grants no read

    // Regions: the annotation struct after '+', and the 'RegionRef' methods the compiler calls on it
    ErrorNotRegion = 1154,      // A reference's region names a struct that does not declare 'is RegionRef'
    ErrorRegionMeth = 1155,     // A region's 'aliasRef', 'dealiasRef', 'free' or 'mark' not of the shape the compiler calls it with
    ErrorRegionSet = 1156,      // A region whose declaration contradicts itself: 'is Move' (one owner per value) with an 'aliasRef' method (another owner), or with 'Traced' (a collector for a value one owner frees)
    ErrorRegionRefUse = 1157,   // 'RegionRef' anywhere but a struct's 'is' list: the type a reference points at, or the 'is' of a trait, enum or variant

    // Traced regions: a region ref declaring 'Traced', and where its references may be held (ir/types/region.c)
    ErrorTracedUse = 1169,      // 'Traced' declared by a type that is not a region ref: a struct not declaring 'RegionRef', a trait, an enum or a variant
    ErrorTracedMark = 1170,     // A region declaring 'Traced' with no 'mark' method for its trace to call
    ErrorTracedHeld = 1171,     // A traced reference held inside what a region that is not traced allocates: 'Rc[T]', 'Uni[T]' with T holding one
    ErrorTracedGlobal = 1172,   // A global or static whose type holds a traced reference, which no collector finds
    ErrorTracedBorrow = 1173,   // A traced region's reference to a value that holds a borrowed reference, which its trace cannot see and no lifetime covers
    ErrorTracedRaw = 1174,      // mem.writeRaw or mem.moveRaw of a type holding a traced reference: placing one in raw memory no collector traces (an arena's, a pool's, a collection's)
    ErrorTracedRefKind = 1175,  // An owning virtual reference into a traced region, whose trace could not find its header
    ErrorTracedPerm = 1176,     // A traced region's reference whose permission is a lock permission, which a traced region does not take: its lock would sit where the collector finds the value, and no owner is counted for a borrow's guard

    // Intrinsics: '@intrinsic' declarations, checked against the compiler's registry (ir/stmt/intrinsic.c)
    ErrorIntrinsicPlace = 1160, // '@intrinsic' on a function not of the core package -- of its root, a submodule, or a plain struct one declares: another package's, a method taking 'self', a generic type's or a trait's
    ErrorIntrinsicName = 1161,  // '@intrinsic' on a function whose name the compiler's registry does not define
    ErrorIntrinsicSig = 1162,   // An intrinsic declared with a signature other than the registry's: type parameters, parameters or return type
    ErrorIntrinsicBody = 1163,  // A body written for an intrinsic the registry gives no fallback, or none where it has no lowering to use instead
    ErrorIntrinsicType = 1164,  // An intrinsic instantiated at a type outside its type class: one with no size, or for an atomic operation one that is not an integer of 8 to 64 bits, bool or a raw pointer, as the operation allows

    // The compiler's own invariants. This is the one code no source is supposed
    // to be able to produce, and so the one code with no scenario: reaching it
    // means a compiler defect, not a bad program. See errorUnreachable.
    ErrorUnreachable = 1075,    // A state the compiler had established cannot happen

    // Macro methods
    ErrorBareMbr = 1077,        // A macro method's body names a member of its type without 'self.'

    // Syntax the language no longer has
    ErrorColonBlock = 1078,     // ':' where a block should start; indentation does not delimit a block

    // Visibility
    ErrorBadPub = 1079,         // 'pub' on something that has no namespace to be visible outside of

    // Storage
    ErrorBadStatic = 1080,      // 'static' where there is no per-instance copy to share: not a variable, or in an inline fn

    // Name folding
    ErrorBadFold = 1081,        // A 'use' clause where none may be written, or naming what cannot fold

    // Lexer
    ErrorLitOverflow = 1082,    // An integer literal whose digits do not fit in 64 bits
    ErrorFloatRange = 1159,     // A float literal whose value is past its type's range: f32 unless suffixed 'd' or 'f64'

    // Literals: a value and the type it is built at
    ErrorLitRange = 1158,       // An integer literal whose value does not fit its type: its suffix's, the one it is given, or the i32 it defaults to

    // Virtual dispatch
    ErrorGenericVtable = 1087,  // A trait requiring a generic method, which has no one signature a vtable slot could hold
    ErrorPrivateVtable = 1258,  // A trait's private method or field reached through a virtual reference: the vtable holds public members only
    ErrorPrivateMatch = 1505,   // A type that meets a trait's requirement only with a member private to its module, wanted as that trait from another module: as a reference to it, or as a generic's argument

    // The closed family: 'enum'
    ErrorEnumAbstract = 1088,   // 'enum trait': an enum's variant set is its identity, so no abstraction corresponds to one
    ErrorOpenTrait = 1089,      // Variants declared inside a trait, which is open; a closed set is an enum
    ErrorVariantDcl = 1090,     // A variant restating what its enum decides: its base, or its type parameters
    ErrorDupTag = 1091,         // Two variants holding the same tag value
    ErrorTagWidth = 1092,       // A tag value its discriminant cannot hold: outside the integer type the enum declared or the one its base settled, or none holds it
    ErrorBadUnsized = 1093,     // '@unsized' where there is no variant padding to decline
    ErrorNoVariants = 1094,     // An enum declaring no variants
    ErrorEnumEquality = 1095,   // '==' on an enum with a variant that carries fields and declares no '=='

    // Nominal is-a conformance, asserted with 'is'
    ErrorExtends = 1096,        // A base clause that may not stand where it is written: 'extends' on an abstraction, or either clause twice
    ErrorIsaFields = 1097,      // A trait's fields not declared by the type, in the trait's order, at position 0
    ErrorIsaMulti = 1098,       // A trait after the first in an 'is' list requiring fields, which only the first may

    // 'trait' as a modifier on the kind
    ErrorDupTrait = 1099,       // 'trait' written twice: by itself it already means 'struct trait'
    ErrorUnbuiltKind = 1100,    // A kind of declaration the grammar admits and the compiler does not build. Also the retired in-file 'mod name { }' block, recognised only to refuse it

    // 'extends': enriching a concrete type with methods
    ErrorExtendsBase = 1101,    // What an 'extends' names cannot serve as a concrete base
    ErrorExtendsField = 1102,   // A field declared by a type that extends a concrete base, which may add none
    ErrorExtendsOverride = 1103,// A name of the base redeclared by the enriching type, enum extension or module, which may not override

    // A type body's 'use': folding a sibling enrichment's methods in
    ErrorUseSibling = 1104,     // A type-body 'use' naming what is not a sibling of this type, or a member that does not fold from one

    // 'extends': an enum adding variants to another enum's variant set
    ErrorEnumExtends = 1105,    // What an enum's 'extends' names cannot be its base, or what such an enum may not declare: a requirement, a common field, a discriminant, a macro, or an 'is' of its own
    // 1106 was ErrorEnumExtendsSize; an extension's variants are copies with their own layout, so an added one may be any size

    // 'mod': the declaration that names a file's module
    ErrorModDcl = 1107,         // A 'mod' declaration where the module is already established: not its file's first statement, or a second one

    // A module's 'use' on a global: folding a singleton's members in as its own names
    ErrorUseGlobal = 1108,      // A global whose type cannot be a fold's source: not a struct, or an abstraction

    // The folder sweep: a module's files are the files of its folder
    ErrorModName = 1109,        // A 'mod' declaration naming something other than the module's folder, or a one-file submodule's file, which is what names it
    ErrorDupFile = 1110,        // Two files of one module sharing a basename, which leaves neither nameable
    ErrorModFile = 1111,        // A file brought into a module that another module already holds, or that this one already swept in

    // Folder modules: a subfolder holding its own designated file is a submodule
    ErrorModFolder = 1112,      // A designated file, or a one-file module, beneath an organisational folder, which is no module: a module sits directly in its parent module's folder

    // Import within the tree: a module reaches its neighbours through the registry its parent is
    ErrorModReach = 1113,       // An 'import' walking a path to a file inside a module tree, or a module naming its own parent: a module in a tree is reached by name, never by a path that happened to arrive at it. Also a standalone 'use' naming a module that is not a submodule of this one: itself, an ancestor, or one beside it

    // 'include', retired: a module's files are its folder's files
    ErrorInclude = 1126,        // An 'include' statement: a file joins a module by being in its folder, so nothing brings one in

    // A module's standalone 'use': folding an enum's variants, or a submodule's names, in as names of the module
    ErrorUseEnum = 1114,        // A module's standalone 'use' naming neither an enum declaration nor a module: another kind of name, an 'alias' of a type, or an instance of a generic enum

    // A pattern's bare variant, looked up in the matched value's enum
    ErrorPatArgs = 1115,        // A pattern's variant found only in the matched value's enum, written with type arguments that value supplies

    // One import of a module per module: a second is refused, identical or not [Jon 23 Sep]
    ErrorDupImport = 1116,      // A second import of one module: the same import again, or one that differs in what its 'use' clause folds or in its 'pub'; likewise a second standalone 'use' of one submodule

    // A match's patterns: values alone, 'is', comparison and range patterns joined by '|'
    ErrorPatBare = 1117,        // A condition where a match expects a pattern, '!b' or 'n > 3': a value alone is compared with the matched value, and whether a condition may stand for a pattern is not decided

    // A path through an abstraction: 'Trait.name', 'Enum.name'
    ErrorAbstractMeth = 1118,   // A trait's or enum's method named through it, which owns no code for it: each implementer or variant owns a copy

    // Attributes, which are keywords: '@opaque', '@unsized', '@c', '@initpure', '@intrinsic'
    ErrorUnkAttr = 1119,        // A '@' word that names no attribute

    // Moves: what a move-typed value may be moved out of
    ErrorMoveOut = 1120,        // A move-typed value moved out through a reference that does not solely own it: a borrowed one, or a shared (aliasable) owning one
    ErrorMoveRawPtr = 1539,     // A move-typed value (one that finalizes or owns) moved out through a raw pointer, which owns nothing (`*p`, `(*p).(a)`, `p[i]`, a function handing back `*p`): what holds the place still finalizes it. `mem.readRaw(p)` moves it out, leaving the place holding nothing; only an '@intrinsic' body (readRaw's fallback) is let through. A copy through `*p` is not refused

    // 'mod A extends B': a module reusing another module's public names
    ErrorModExtends = 1122,     // What a module's 'extends' names cannot be reused: not a module, a trait (conforming to a module trait is not built), the module itself or one it contains, or a path (a loop of 'extends' is ErrorImportLoop)

    // Comparing references: '==' and ordering read through to the values, '===' asks whether they are the same place
    ErrorRefNoCompare = 1123,   // '==', '!=' or an ordering on references whose referent has no such operator; on slices whose elements have no '==', or an ordering on slices, which have none; or on virtual references, whose referents have no comparison built
    ErrorRefCompareMixed = 1124, // A comparison with a reference on one side and a value on the other: both are read through, or neither
    ErrorSameNotRef = 1125,     // '===' or '!==' on a value that is neither a reference nor a pointer, which has no place to be the same as

    // A module's standalone 'use' folds a namespace reached without an import; an imported module is folded by its import's clause
    ErrorUseImported = 1127,    // A standalone 'use' naming a module this module reaches through an import, whose names its import's own 'use' clause folds

    // One-file modules: a file of a module's folder whose first statement is 'mod' is a submodule of its own
    ErrorModFileFolder = 1128,  // A one-file module beside a module folder of the same name in one parent's folder: 'lexer.cone' declaring 'mod' beside 'lexer/lexer.cone'

    // The build description: the file that says which files make up each module of one package, and where each import is
    ErrorBuildDesc = 1129,      // A build description that is not well formed: a setting, module, file or import line that cannot be read, a name written twice, a module listing no file
    ErrorBuildModName = 1130,   // A 'mod' line naming a module other than the one the build description lists its file in, or imports it as
    ErrorBuildImport = 1131,    // An 'import' in a described module that the build description provides nothing for: the compiler never searches for one

    // 'extern' says a declaration is defined elsewhere; '@c' says its symbol takes C naming
    ErrorCAttr = 1132,          // '@c' written wrongly or where nothing has a symbol for it to name: a bad argument, a type, an anonymous, generic or inline fn, an intrinsic, a trait's method, a generic module, the retired 'extern system'
    ErrorCNameTwice = 1133,     // A bare '@c' (or '@c(system)' where the module is already system) on a fn whose module already gives it that C naming
    ErrorBadExtern = 1134,      // 'extern' on a declaration an importer needs the body of -- inline, generic, an intrinsic, a trait's or a generic type's method -- or on something not a fn or a global
    ErrorLlvmName = 1541,       // A function or global whose final C name (its own '@c("...")', or its C-named module's prefix and its name) begins 'llvm.': LLVM's names for its intrinsics, which are no symbol to link and which the code generator cannot select. Pointed at the declaration
    ErrorCNameConflict = 1152, // One C name declared two ways in one compile: functions of differing signatures, globals of differing type or permission, a function and a global, or a symbol the compiler generates itself
    ErrorSoaNoColumn = 1624,    // 'ps[i].f' over a type declaring SoaLayout where 'f' names no column: the row type has no field of that name (a method of the list, a misspelling). The message names the row type and the name
    ErrorSoaRowBorrow = 1625,   // A borrow of a whole row of a SoaLayout type, '&ps[i]', '&mut ps[i]' or '&uni ps[i]', or a whole row changed in place, 'ps[i] += r': the row is split into columns, so no one value exists to borrow or change. The message names the column form, '&uni ps.pos[i]'
    ErrorNoAliasAttr = 1623,   // '@noalias' on a fn that cannot carry it: one not returning a pointer or thin reference, or an inline one whose value is not the call that allocates
    ErrorCNameDefTwice = 1153,  // One C name defined twice in one compile: two bodies the linker would see, or two defined globals

    // A module trait, and a module conforming to one with 'is'
    ErrorModIs = 1135,          // A 'mod' line's 'is' naming something other than one module trait by one name -- a struct trait, a module, a path, a list -- or written before 'extends'
    ErrorModTraitBody = 1136,   // A module trait's body holding something other than a function or a global: a type, an import, a 'use', a macro, a generic fn, an overload name
    ErrorModTraitMissing = 1137, // A module conforming to a module trait declares nothing under a member's name, and the trait gives that member no default
    ErrorModTraitMismatch = 1138, // What a conforming module declares under a member's name is not the member's kind, signature, type or permission

    // The module order: imports form a DAG at every scale
    ErrorImportLoop = 1139,     // Modules that depend on each other round a loop -- by importing a module or a name of it, by 'extends', or by containing it

    // A module's 'init' and 'final'
    ErrorGlobalUninit = 1140,   // A global declared without an initial value that its module's 'init' never assigns, or whose module has no 'init'
    ErrorModLifecycle = 1141,   // A module's 'init' or 'final' not declared as 'fn @initpure init()' or 'fn final()'

    // A generic module, 'mod stack[T];'
    ErrorGenModBare = 1142,     // A generic module named without type arguments where only an instance has members: a path through it, an import's 'use' clause or default fold of it, 'extends' or a standalone 'use' naming it
    ErrorGenModBody = 1143,     // A generic module holding what an instance is not yet built for: a generic submodule, a module trait
    ErrorGenModRoot = 1144,     // An executable's root module declared generic: nothing can instantiate the program

    // A file's header: its 'mod' line, then its imports
    ErrorNoModDcl = 1145,       // A module's first file -- designated, one-file, lone, or first listed in a build description -- not opening with its 'mod' line
    ErrorImportLate = 1146,     // An 'import' not right after the 'mod' line: after a declaration, or in a module's file that has no 'mod' line

    // Generating a library's include file
    // 1147 was ErrorIncSubmodule, a reach into one of the root's submodules; the include file now writes a nested module block for it
    ErrorIncWrite = 1148,       // The include file cannot be written, or would overwrite a source file of the compile
    ErrorIncCheck = 1149,       // The generated include file could not be completed, or does not parse and name-resolve as the package's module: a compiler limitation or bug

    // Enum methods
    ErrorEnumValueDispatch = 1150,  // An enum's method called on a value of the enum: the variant's would be chosen by the tag, which is not built for a value receiver

    // 'mixin', retired: conformance is declared with 'is' on the declaration line
    ErrorMixin = 1151,          // A 'mixin' statement in a type's body: what it took in is named in the 'is' list of the type, the enum or the variant

    // Moving out of a field
    ErrorMoveField = 1166,      // A move-typed value moved out of a field -- a struct's or a tuple's, or what an owning reference held in one points at -- which would leave the struct with a hole in it
    ErrorMoveElem = 1121,       // A move-typed value moved out of an indexed element: of an array held by value -- a variable's, a parameter's or a temporary's -- which would leave the array with a hole in it; of a slice or an array reached through a borrow; or of a type's `[]` place (`let s = l[0]` on a `List[String]`). The message names `&x[i]`, `<->` / `swap` and `remove`

    // The built-in traits 'Move' and 'Copy'
    ErrorCopyMove = 1167,       // 'is Copy' on a type that moves: it declares 'Move' too, or has a 'final', a field that moves, or a base that moves

    // The orderings an atomic intrinsic of core's 'mem' is given (ir/stmt/intrinsic.c, intrinsicCallCheck)
    ErrorAtomicConst = 1177,    // An ordering that is not a constant where the call is written: not a MemOrder variant's literal, nor a const holding one
    ErrorAtomicOrder = 1178,    // An ordering the operation forbids: a load's Release or AcqRel, a store's Acquire or AcqRel, a compareSwap failure's Release or AcqRel or one stronger than its success

    // '@threadlocal' globals
    ErrorThreadLocalPlace = 1179, // '@threadlocal' anywhere but after a module global's 'let' or 'var': on a local, a static, a parameter, a field, a module trait's global, a function or a type, or before the word
    ErrorThreadLocalImm = 1180, // '@threadlocal' on a 'let' global: a copy per thread of a value no thread can change is the same as one copy
    ErrorThreadLocalInit = 1181, // A '@threadlocal' global, not 'extern', with no initial value: every thread's copy starts from it, and a module's 'init' runs on one thread
    ErrorThreadLocalFinal = 1182, // A '@threadlocal' global whose type needs finalizing: nothing yet runs a finalizer as a thread ends

    // The built-in marker 'AtomicValue' (ir/types/struct.c, structAtomicValueCheck; ir/stmt/const.c)
    ErrorAtomicValueShape = 1183, // 'AtomicValue' declared by something other than a struct of exactly one field: a trait, an enum, a variant, or a struct of no fields or several
    ErrorAtomicValueType = 1184, // An atomic value's one field of a type no atomic operation acts on: not an integer of 8 to 64 bits, a bool or a raw pointer
    ErrorAtomicValueConst = 1185, // A 'const' whose type holds an atomic value: each use of a const is a fresh copy, which no atomic operation could share

    // Generic constraints: 'where T is Name && ... || ...', and '[T Name + Name]' (parser/parsefnflow.c, parseWhere; ir/meta/generic.c)
    ErrorWhereUnmet = 1186,     // An instance of a generic function or type whose type arguments do not meet one of its constraints
    ErrorWhereAbsent = 1187,    // A method or function of a generic type's instance that does not exist there, its 'where' clause unmet
    ErrorWhereForm = 1188,      // A 'where' clause not of the form built: 'T is Name', '+'-joined traits, clauses joined by '&&' and '||', grouped by parentheses
    ErrorWhereSubject = 1189,   // A 'where' clause's subject that is not a type parameter of the generic or of the generic type it is a member of
    ErrorWhereTrait = 1190,     // What a 'where' clause's subject 'is' names no trait: a generic type, or a generic trait given no type arguments
    ErrorWhereNoParms = 1191,   // A 'where' clause on a declaration with no type parameters to constrain: not generic, nor a member of a generic type
    ErrorGenParmOr = 1192,      // '||' after a type parameter's traits, '[T A || B]': those are all required, and a choice is written in a 'where' clause

    // The built-in marker 'ThreadSafe' (ir/types/region.c, regionThreadSafeUseCheck)
    ErrorThreadSafeUse = 1193,  // 'ThreadSafe' declared by a type that is not a region ref: a struct not declaring 'RegionRef', a trait, an enum or a variant

    // The thread check: the built-in marker 'Sendable' (ir/meta/generic.c, ir/itype.c, ir/types/reference.c)
    ErrorNotSendable = 1194,    // An instance whose 'T is Sendable' is unmet: the argument holds a borrow, a raw pointer, a non-race-safe owner, an owner of a region not declaring ThreadSafe, or a traced reference

    // The 'Never' return type (ir/stmt/fndcl.c, ir/stmt/return.c)
    ErrorNeverReturns = 1195,   // A function returning 'Never' that can return: it does not end in a call that does not return, or it says 'return'

    // A match's value alone (ir/exp/cast.c)
    ErrorPatType = 1196,        // A type alone as a match pattern, other than a variant of the matched value's enum named bare: a value alone is compared with '==', and narrowing is written 'is'

    // The alias statement (parser/parsemod.c, parser/parsetype.c)
    ErrorTypedef = 1197,        // A 'typedef' statement: an alias is declared 'alias Name = type;'
    ErrorAliasEq = 1198,        // An 'alias' statement with no '=' between its name and its target

    // The managed reference type, 'Rc[mut, Node]' (ir/exp/fncall.c, ir/types/reference.c)
    ErrorRefTypeArgs = 1199,    // A region given other than one or two arguments as a reference type: an optional permission, then the value type
    ErrorRefTypePerm = 1200,    // A region's reference type whose first of two arguments is not a permission, or whose value type is one
    ErrorPermNotRegion = 1201,  // A permission given as an argument to a type that is not a region: only a managed reference type takes one
    ErrorPlusRefType = 1202,    // A single or virtual managed reference type written '+R-perm T' outside a match pattern's root: it is 'R[perm, T]'

    // The owning array reference, '+[]R T', which the language does not have (parser/parseexpr.c)
    ErrorOwnedArrayRef = 1203,  // '+[]', as a type or an allocation: an owned runtime-sized array is a List, shared as 'Rc[List[T]]'; a borrowed slice is '&Array[T]'

    // The array type, 'Array[T, n]' (ir/types/array.c, ir/exp/nameuse.c)
    ErrorArrayTypeOld = 1204,   // '[n; T]' as a type, the old spelling: an array type is 'Array[T, n]'
    ErrorArrayTypeArgs = 1205,  // 'Array' given no size, or used without its brackets: it takes an element type, then one size for each dimension
    ErrorArrayTypeElem = 1206,  // 'Array[...]' whose first argument is not a type: the element type comes first, then the sizes

    // A number's conversion, 'u64.from(count)' (ir/exp/fncall.c, ir/exp/typelit.c)
    ErrorNbrBracket = 1207,     // 'u64[count]': a number type takes no '[...]'; a conversion is the method 'u64.from(count)'
    ErrorNbrParse = 1597,       // A number type's 'parse' given other than one value, or named without a call: 'i32.parse(text)' reads one text
    ErrorNbrTryFrom = 1598,     // A number type's 'tryFrom' given other than one value or a value that is not a number: 'u8.tryFrom(x)' converts one number
    ErrorNbrFrom = 1208,       // A number type's 'from' named without a call, given other than one value, or given a value that does not convert: bool's takes a number, reference or pointer, every other's a number

    // Construction, 'Point(1, 2)', and the 'init' that fills a value in place (ir/exp/typelit.c, ir/exp/fncall.c, ir/stmt/fndcl.c, ir/flow.c)
    ErrorStructBracket = 1209,  // 'Point[1, 2]': a struct's value is constructed 'Point(1, 2)'; an enum's variant likewise, 'Some(5)' (ErrorVariantBracket)
    ErrorNewType = 1210,        // A construction of what cannot be constructed: not a struct (a number converts with 'from'), an enum's variant, a trait or an enum
    ErrorInitNone = 1211,       // No 'init' takes a construction's arguments, or several the struct declares do: one it declares is preferred to the implicit field-wise one
    ErrorInitCall = 1212,       // An 'init' called by name, 'self.init(1)': an init runs only in a construction, 'Point(1, 2)'
    ErrorPermNew = 1213,        // '&new' other than as the 'self' of a method that returns nothing: it is an initializer's reference to memory not yet filled
    ErrorInitDcl = 1214,        // A struct's method named 'init' that does not take 'self: &new' first, or returns a value: an init fills its value in place
    ErrorInitSelf = 1215,       // In an init, 'self' used before '*self = value' fills it on every path, used other than through '*self', a field or a method call, or not filled when it returns

    // Allocation, 'Rc[mut, Node](1)' and 'trynew' (ir/exp/allocate.c, ir/exp/typelit.c, ir/types/reference.c)
    ErrorPlusAlloc = 1216,      // An allocation written with '+', '+Rc 5', '+Rc-mut Node[1]', '?+Rc 5' or '+<Rc-mut Rect[3]': an allocation is written 'Rc[i32](5)' or 'Rc[mut, Node](1)', one that may fail 'trynew Rc[i32](5)'
    ErrorTryNewValue = 1217,    // 'trynew' on a type that is no managed reference: only an allocation in a region may fail; a value is constructed by its name, 'Point(1, 2)'

    // Contents after '<-': listed values, 'n of x', 'fill x' and 'k: v' (parser/parseexpr.c, ir/exp/contents.c, ir/types/array.c)
    ErrorFillLiteral = 1218,    // The fill literal '[n; x]': an array of n copies is constructed with its contents, 'Array[T, n]() <- fill x'
    ErrorRepeatCount = 1219,    // The count of 'n of x' out of 0 through 4294967295, or, in an array's contents, not a constant
    ErrorArrayContents = 1220,  // An array constructed without contents, with init arguments, or with contents that do not fill it exactly
    ErrorFillSize = 1221,       // 'fill x' on a collection that does not say how full it is: it declares no 'len()' or no 'capacity()'
    ErrorPairAppend = 1222,     // A pair 'k: v' given to a collection whose '<-' takes no key and value, or to an array
    ErrorEntryPlace = 1223,     // 'n of x', 'fill x' or 'k: v' where no '<-' takes it apart: inside a tuple that is itself appended

    // The retired 'into' operator (parser/parseexpr.c)
    ErrorInto = 1224,           // 'x into T': a value converts with 'T.from(x)'; a reference narrows to a variant with a check, by a 'match' or 'if let &Variant(x) = &value'

    // Construction, continued (ir/exp/assign.c)
    ErrorInitRecurse = 1225,    // In a declared init, '*self = T(...)' whose construction selects that same init: self is filled by the fields' names, 'Point(x: 1, y: 2)'

    // Allocation, continued (ir/exp/typelit.c)
    ErrorAllocValue = 1226,     // An allocation of a type no init constructs (a number, an array, a tuple, an enum or its variant, a reference) given other than one value of it: 'Rc[i32](5)'; or an 'Array[T]' body its region cannot own: of elements that move, or in a traced region of elements that hold traced references or need finalizing
    ErrorNewFinished = 1227,    // 'Point(p)', p already a Point: a finished value needs no construction; an allocation takes one as its value, 'Rc[Point](p)'
    ErrorTryNewContents = 1228, // Contents after '<-' on a 'trynew' that is not an array's allocation: allocate, then append on Some (ir/exp/contents.c)

    // Constant expressions, folded where a constant is required (ir/exp/literal.c, litFoldConst)
    ErrorConstOverflow = 1229,  // An operation on constants whose result its type cannot hold: '255u8 + 1u8', a float past its range, a float converted to an integer that cannot hold it
    ErrorConstDivZero = 1230,   // A division or remainder of constants by zero
    ErrorConstShift = 1231,     // A shift of a constant by its type's width or more, or by a negative amount

    // Named lifetimes (ir/types/lifetime.h)
    ErrorLifetimePlace = 1232,  // A lifetime named where none is checked: outside a function's signature or a struct's fields, on a borrow, in a function's brackets, or ''static' inside a parameter's reference
    ErrorLifetimeUndeclared = 1233, // A lifetime a struct's fields or a 'where' clause name that is not declared: a struct's second undeclared name, a borrow of none in a struct declaring lifetimes, a name no type of the signature holds
    ErrorLifetimeArgs = 1234,   // A use naming lifetimes its type does not declare, or not as many as it declares
    ErrorLifetimeOr = 1235,     // A lifetime comparison under '||' or '!' in a 'where' clause: lifetimes are never instanced, so only '&&' joins one

    // A type's members (ir/stmt/fielddcl.c)
    ErrorPubFieldPrivType = 1236, // A 'pub' field whose type names a type private to its module: code outside the module would reach into a type it cannot name

    // Literals and implicit coercion
    ErrorNullNotPtr = 1237,     // A 'null' wanted as something other than a raw pointer, or where nothing says which raw pointer type it is
    ErrorBoolNotNbr = 1238,     // A bool where a number is wanted: a bool converts to a number only explicitly, 'T.from(b)'
    ErrorPtrSizedAs = 1257,     // 'as' between usize or isize and a fixed-width number: a pointer's width differs by target, so it converts, 'T.from(x)'

    // 1239 was ErrorDefineName (isDefined, definedInt), retired with them

    // Invariant lifetimes (ir/types/lifetime.h)
    ErrorBrand = 1240,          // A value of one invariant lifetime where another is wanted: another arena's key, an arena and a key of different brands, or a brand lost or gained
    ErrorBrandLoop = 1241,      // A value whose invariant lifetime a loop's pass minted, kept where a later pass or the code after the loop could use it
    ErrorKeyAccess = 1242,      // A key, a reference of an invariant lifetime, dereferenced or reached through: only its arena's '[]' reaches what it names
    ErrorLifetimeInvariant = 1243, // An invariant lifetime ordered by '>=', equated with an ordinary one, named where an ordinary one is declared, on a slice or virtual reference, or not one the function names
    ErrorKeyBorrow = 1244,      // A key to a value that holds a borrow: a value in a dynamic arena outlives every scope

    // Lock permissions: a struct declaring 'LockPermission' in a managed reference's permission slot (ir/types/permission.c, ir/exp/borrow.c)
    ErrorNotLockPerm = 1245,    // A struct in a managed reference's permission slot that does not declare 'is LockPermission'
    ErrorLockPermShape = 1246,  // A lock permission whose methods are not the shape the compiler calls: no 'acquireMut' and 'releaseMut', a read pair half declared, a method taking more than 'self' or returning a value
    ErrorLockRegion = 1247,     // A lock permission on a region it does not fit: one owner ('Uni'), a region not counting owners, a cross-thread lock on a single-thread region or the reverse, or a virtual reference (a traced region is ErrorTracedPerm)
    ErrorLockAccess = 1248,     // A lock-managed reference read, written or lent without the borrow that takes its lock: '&mut *p', '&*p'

    // Lifetime bounds: '[T + 'a]', 'where T + 'a', '&<Trait + 'a' (ir/types/lifetime.h)
    ErrorLifetimeBound = 1249,  // A lifetime bound not met or not built: a borrow that is not global given for a ''static' bound, a value holding a borrow not known to last ''a' coerced to '&<Trait + 'a', a value holding a borrow that is not global made an owning virtual reference ('Uni[Trait]', bounded by ''static'), a bound on a generic type's parameter

    // Actors: 'actor Name { ... }' (parser/parseactor.c, ir/types/actor.h). A
    // behaviour's argument that is not Sendable is ErrorNotSendable; the state
    // reached through a handle is ErrorNotPublic
    // 1250 was ErrorActorReturn; a behaviour may return a value, which a reply carries back to an 'await'
    ErrorActorMember = 1251,    // What an actor's body may not hold, or a form of it not built: a 'pub' field, a static, a 'pub' function without 'self', a 'pub fn' method other than 'init', a behaviour without 'self' or named 'init' or 'final', a generic behaviour, a macro, a 'use', an 'extern' or a 'self' of another kind; a generic actor that names a lifetime among its type parameters, its 'is', 'extends' or an attribute
    ErrorActorRuntime = 1252,   // An actor declared in a module that does not import the actors package it runs on

    // GPU targets: what a SPIR-V module cannot hold, refused where it is
    // written (ir/flowloan.c, "GPU targets"; genllvm/genllvm.c, genlGpuCalls)
    ErrorGpuRefChoice = 1253,   // A reference, or a value holding one, chosen at run time: an 'if' or 'match' whose arms point at different places, or a holder used after paths that gave it different ones
    ErrorGpuRefIndexed = 1254,  // An array or slice whose elements hold references, indexed by a value known only at run time
    ErrorGpuRefGlobal = 1255,   // A module global or static whose type holds a reference
    ErrorGpuRecursion = 1256,   // A function that calls itself, directly or through others

    // Compute entry points, '@compute(x, y, z)' (ir/stmt/fndcl.c, fnDclComputeCheck;
    // genllvm/genlgpu.c), and what a kernel's slices may come from
    ErrorComputeSize = 1259,    // A workgroup size that is not a constant integer from 1, or one over WebGPU's limits: more than 256 invocations, or z over 64
    ErrorComputeAttr = 1260,    // '@compute' where no entry point can be: a method, a generic, an inline or intrinsic function, one with '@c', an anonymous one; or two entry points of one name
    ErrorComputeSig = 1261,     // An entry point's signature: a return value, a parameter neither Invocation, a slice nor a struct by value, a second Invocation, or more buffers than a kernel binds
    ErrorComputeData = 1262,    // What a kernel's buffer holds: anything but 32-bit numbers and structs and fixed arrays of them
    ErrorComputeTarget = 1263,  // An entry point compiled for SPIR-V's OpenCL form, which has none
    ErrorGpuSliceOrigin = 1264, // In a kernel, an element of a slice or pointer reached by arithmetic from something that is neither a buffer parameter nor a fixed array

    // What a GPU's invocations share: '@workgroup' globals (parser/parsetype.c,
    // ir/stmt/vardcl.c) and atomics (genllvm/genlgpusync.c)
    ErrorWorkgroupPlace = 1265, // '@workgroup' anywhere but after a module global's 'let' or 'var', or beside '@threadlocal'
    ErrorWorkgroupImm = 1266,   // '@workgroup' on a 'let' global: a workgroup's copy is there for its invocations to change
    ErrorWorkgroupInit = 1267,  // A '@workgroup' global given an initial value: a workgroup's copy starts undefined, and nothing writes a value into it
    ErrorWorkgroupData = 1268,  // What a '@workgroup' global holds: anything but 32-bit numbers, their atomics, and structs and fixed arrays of them
    ErrorGpuAtomicPlace = 1269, // In a kernel, an atomic operation on memory invocations do not share: a local, or a global not '@workgroup'

    // Closures in GPU code, the static form only (ir/exp/closure.c, ir/iexp.c)
    ErrorGpuClosureData = 1298, // A closure literal in GPU code holding what a GPU has none of: a variable it borrows, or a state entry, whose type holds an owning reference, a function or virtual reference, or a raw pointer
    ErrorGpuClosureRef = 1299,  // A closure in GPU code made a function reference, '&fn(...)', or a virtual reference ('&<Trait', an owner of a trait): only a generic bound by a signature takes one there, inlined

    // 'await' in an actor's behaviour (ir/exp/await.c; its seam, ir/flowpath.c)
    ErrorAwaitPlace = 1270,     // 'await' outside an actor's behaviour: in a function, a method of another type, or an actor's 'fn' -- its 'init', its 'final' or a synchronous helper -- which no dispatcher runs as a message
    ErrorUnbuiltAwait = 1271,   // An 'await' every seam rule accepted, where its continuation is not built: one not on a behaviour, one whose record holds a traced reference
    ErrorSelfActorPlace = 1272, // 'selfactor' outside an actor's method: in a function, a method of another type, or an actor's 'final'
    ErrorBehaviourWords = 1273, // 'async' without 'fn', or 'async fn' anywhere but in an actor's body: the two words together declare an actor's behaviour, and 'async' means nothing alone
    ErrorAwaitVoid = 1274,      // 'await' on a behaviour that returns nothing, which sends no reply: a caller that needs to know it finished awaits one that declares a return type
    ErrorBehaviourSend = 1275,  // 'self.m()' on one of the actor's own behaviours where it cannot be sent: in its 'final', in a function that is not one of its methods, or through a state that is not the method's own 'self'

    // A condition on one entry of a type's 'is' list, 'is Move if T is Move' (ir/types/struct.c)
    ErrorIsCondNoParms = 1276,  // A condition on an 'is' entry of a type with no type parameters, so nothing to vary by instance
    ErrorIsCondCopy = 1277,    // 'is Copy if ...': Copy is what a type is when nothing makes it move, so the condition is written on Move
    ErrorUnbuiltIsCond = 1278,  // A condition on an 'is' entry of a trait or an enum's variant, which is not built

    ErrorAwaitLeftCall = 1279,  // A borrow, or a place's base, written to the left of an 'await' in its statement and made by a call: it would be used after the seam, and only a plain path (a local, 'self', a field) is reached again there

    // 1280 was ErrorAwaitUnused; an awaited operation's unused result is warned, WarnDiscard

    // An actor's 'init' runs on the state in the actor's block (parser/parseactor.c)
    ErrorActorStateInit = 1290, // An actor's state constructed anywhere but the making of the actor (its handle's initializer, and its init's '*self = Self(...)'), by its fields' names or an 'init': a state in no actor, whose sends reach nothing

    // Futures: a behaviour's value stored and awaited later (actors.Future[T])
    ErrorAwaitNotFuture = 1281, // An 'await' on a value that is no future, behaviour's reply or operation: it waits for no answer
    ErrorFutureVoid = 1282,     // The value of a call of a behaviour returning nothing is used: there is no future to keep
    ErrorAwaitMethod = 1283,    // A type's 'await' method, which makes it awaitable, that takes more than 'self' or returns neither an actors.Awaitable[R] nor an actors.Future[T]

    // 'Sized' and 'DynSized', granted by the compiler from a type's size (ir/types/struct.c)
    ErrorSizeMarkerUse = 1296,  // 'Sized' or 'DynSized' declared by a type: both are granted, by whether the type's size is known at compile time or carried by a reference to it, and a declaration could only contradict that

    // 'Immutable', declared by a type such as 'str' (ir/types/reference.c)
    ErrorImmutableWrite = 1297, // A permission that writes through a shared path ('mut', 'mut1', a lock permission) on a reference to a type declaring Immutable: nothing changes it through a reference

    // Hashing: core's Hash trait, and the hash the compiler supplies for a struct declaring it
    ErrorHashFloat = 1330,      // A struct declaring Hash with no hash of its own has a float field: NaN is not equal to itself and -0 is equal to 0, so no hash of the bits agrees with ==
    ErrorHashField = 1331,      // A struct declaring Hash with no hash of its own has a field whose type is not Hash, so the compiler has nothing to feed for it
    ErrorHashNoEq = 1332,       // A type declaring Hash has no '==': a hash is only meaningful against the equality that decides which keys are the same

    // Lending a body: a type body's 'use str via view'
    ErrorLend = 1333,           // A 'use T via m' that cannot lend: m is no method the type declares, T is an enum or a trait or the type itself, or it folds a member of T that is not a method

    // Characters
    ErrorCharNotNbr = 1334,     // A char where a number is wanted, or a number where a char is wanted: a char converts only explicitly, 'u8.from(c)' and 'char.from(b)'; a non-ASCII character literal is no u8

    // The C boundary
    ErrorCPtrConv = 1335,       // A slice or text where a raw pointer is wanted, or a raw pointer or text where a cstr is wanted: a slice's pointer is asked for with 'as', text reaches C as a cstr, and a pointer becomes a cstr with 'cstr.fromPtr'

    // Slices
    ErrorSliceSpelling = 1336,  // The retired spelling of a slice type, '&[]T': a slice is the borrow of the body of a run-time length, '&Array[T]' ('&[]mut T' is '&mut Array[T]', '&[]'a T' is '&'a Array[T]')

    // Literals
    ErrorLitBorrowWrite = 1337, // A string literal where a borrow that writes ('&mut T') is wanted, of a type declaring 'fromLiteral': a literal is lent as a temporary only to a read-only borrow, since a write to it is lost

    // Shape-changing types (ir/shapeinfer.c, ir/reshape.c)
    ErrorShapeMark = 1338,      // A type declaring 'ShapeChanging' that the compiler does not find so from its methods: none writes storage the type owns and lends a borrow. A declaration may only assert what is found
    ErrorShapeReshape = 1339,   // A call that could change the shape of a shape-changing value (a list, a string, an owner such as a 'Uni', whose replacing frees what it owns) while a borrow into it, reached through a path other references share, is still to be used: the change could come through another name for the same value

    // 'each' over cursors (ir/exp/each.c)
    ErrorEachItem = 1340,       // What an 'each' takes out of its cursor cannot be given to its variables: a 'next' that does not answer an Option, an 'iter' giving something with no 'next', variables that do not unpack the tuple item, or an item that moves

    // Serialization: core's Serialize and Deserialize[T], and the record walk the compiler supplies for a struct declaring them
    ErrorSerializeField = 1341, // A struct declaring Serialize or Deserialize[Self] with no body of its own has a field that does not declare it, so the compiler's record walk cannot reach it
    ErrorDeserializeSelf = 1342, // A struct declaring Deserialize[X] with X not itself and no 'deserialize' of its own: the compiler supplies the record read only for Deserialize[Self]

    // Generators (ir/exp/yield.c, parser/parsegen.c)
    ErrorYieldPlace = 1350,     // 'yield' outside the body of a function declared with 'yields'
    ErrorYieldReturn = 1351,    // A 'return' with a value in a generator, which gives its caller values only by 'yield'
    ErrorGenForm = 1352,        // A generator of a form not built: generic, a method, with 'inline' or a 'where' clause
    ErrorGenFrame = 1353,       // A local a 'yield' would keep in the generator's frame that the frame cannot hold: a lock's guard, or a value holding a traced reference
    ErrorStepAwait = 1354,      // An async generator's step called with no 'await' taking it
    ErrorStepPlace = 1355,      // The generator an 'await' steps is no local, parameter or what one alone owns

    // Loop control: a header 'if', a trailing 'if', a loop's 'else' (parser/parsefnflow.c)
    ErrorLoopElse = 1360,       // An 'else' on a loop that cannot run out: a 'while' with no condition
    ErrorTrailingIf = 1361,     // A trailing 'if' after a statement that takes none: only 'break', 'continue' and 'return' end with one

    // 'each' inside '<-' (parser/parseexpr.c, ir/exp/contents.c)
    ErrorEachEntry = 1370,      // An 'each' entry of '<-' written wrongly: with variables and no 'yield', a body in braces, or a 'yield' of nothing
    ErrorDrainItem = 1371,      // 'xs <- each src' over a source whose items come borrowed and move: a borrow cannot be copied out of

    // 'parallel each' (ir/exp/pareach.c)
    ErrorParSource = 1380,      // A 'parallel each' over a source that cannot be split into independent pieces and report its size (a cursor, a generator, a file, a channel), or whose pieces the compiler cannot yet walk
    ErrorParControl = 1381,     // A 'break', 'return' or 'await', or a 'continue' of an outer loop, in a 'parallel each' body
    ErrorParWrite = 1382,       // A 'parallel each' body writes something declared outside the loop (or lends it for writing, or calls a function whose body writes a global), which its pieces would do at the same time
    ErrorParRuntime = 1383,     // A 'parallel each' in a module that does not import the actors package its pieces run on, or in a generator (not built)
    ErrorParElse = 1384,        // A 'parallel each' with an 'else': its passes run at the same time and give no value
    ErrorParCopy = 1385,        // A 'parallel each' body copies a value that is not the pass's own and holds a counted owner whose count is not atomic (an Rc): the copy would write a count the passes share
    ErrorParBuilder = 1386,     // A parallel builder, 'xs <- parallel each ... yield v', whose receiver is not a List (a dictionary is built from a list of pairs after the loop)
    ErrorParFrame = 1388,       // A 'parallel each' in an actor's behaviour, which the behaviour is cut at, walks or reads a borrow or an array held in the behaviour's own frame, which is gone while the pieces run

    // The stopgap until the collector is per actor (ir/exp/pareach.c, ir/types/actor.c)
    ErrorGcStopgap = 1389,      // A 'Gc' (a value holding a reference into a traced region that is not ActorLocal) made or held inside an actor (state field, parameter, allocation, call, literal) or a 'parallel each' (body, header, filter, yield)

    // What a 'parallel each' body may reach (ir/exp/pareach.c)
    ErrorParReach = 1390,       // A 'parallel each' body, header, filter or yield names a value declared outside the loop (or its item) whose type is not safe to share across the passes: it holds, through a field, element, borrow or pointee, an aliasable owner of a region not declaring ThreadSafe (an Rc) or a traced reference

    // Closures (ir/exp/closure.c)
    ErrorClosureParm = 1391,    // A closure parameter written without a type where no signature is expected, or a signature the closure's parameters do not fit
    ErrorClosureRet = 1392,     // A closure whose paths give different types, and whose return type is not written
    ErrorClosureSelf = 1393,    // A closure that names itself: it cannot call itself
    ErrorClosureForm = 1394,    // A closure written where it cannot be built, or in a form it does not take
    ErrorClosureOverload = 1395, // A closure literal meeting overloaded callees it cannot choose between

    // An outside reference that could point at what a 'parallel each' writes (ir/exp/pareach.c)
    ErrorParAlias = 1396,       // A 'parallel each' that writes through its source (mutChunks, mutItems, a zip of them, a '&mut' slice) reads, by a path or as a whole, an outside variable that could reach a written element behind a reference: a read while a pass writes would race

    // Callable references (ir/types/fnsig.c, ir/exp/fncall.c)
    ErrorCallablePerm = 1397,   // A callable given where a '&<fn(sig)' or 'Uni[fn(sig)]' is wanted, refused because of the permission its '()' takes or the borrow lent
    ErrorCallableUse = 1398,    // A value made into a 'Uni[fn(sig)]' or 'Rc[fn(sig)]' that has no pub '()' of that signature
    ErrorClosureTrait = 1399,   // A closure literal given where a trait is wanted that does not have exactly one required method (and no field) for it to fill

    // What a GPU has none of, refused where it is written (ir/exp/borrow.c, ir/exp/allocate.c, ir/iexp.c, ir/types/reference.c, ir/exp/fncall.c, ir/exp/pareach.c, ir/exp/await.c, parser/parseactor.c)
    ErrorGpuUnavailable = 1400, // In GPU code, what a GPU has none of: a function reference ('&name'), a virtual reference made from a reference, an allocation ('Uni[T]()', 'Rc[T]()', ...), an owning reference type written ('Uni[T]', 'Rc[T]'), an actor, a 'parallel each' or an 'await' (threads), or a call of a C library function that is not math (I/O, the allocator): a GPU has no pointers to code, no tables of them, no allocator, no threads and no operating system

    // A virtual reference's trait method met by a stronger 'self' (ir/types/fnsig.c)
    ErrorVtableSelf = 1401,     // A type declaring `is` a trait, or viewed as one behind a virtual reference (`&<Trait`, `Uni[Trait]`), whose method takes a stronger `self` permission than the trait's method declares

    // Value parameters of a generic, '[N usize]' (ir/meta/generic.c, ir/types/array.c)
    ErrorGenValueParm = 1402,   // A value parameter, '[N usize]', that is not built: its annotation is not an integer type, it has another annotation beside it, it is on a generic type alias, or a 'where' clause asks about it
    ErrorGenValueArg = 1403,    // An argument for a value parameter that is not a non-negative integer literal of the parameter's type that fits it
    ErrorGenValueClash = 1404,  // A value parameter inferred as two different numbers: 'dot(&three, &four)' over 'Array[f32, N]' twice
    ErrorGenValueArith = 1405,  // Arithmetic over a value parameter in a type, 'Array[T, N + 1]': a size is written as a number or as a value parameter alone

    // The share check: the built-in marker 'Shareable' and markers after a '+' in a reference type (ir/itype.c, ir/meta/generic.c, ir/types/reference.c)
    ErrorNotShareable = 1406,   // An instance whose 'T is Shareable' is unmet, or a value made a reference marked '+ Shareable' (or '+ Sendable') that is not: the type holds a counted owner whose count is not atomic, a traced reference, or a reference that writes through a shared path ('&mut')
    ErrorMarkUse = 1407,        // A '+' in a reference type followed by something but Sendable or Shareable, or marking a reference that is not virtual ('&<Trait + Shareable', 'Uni[fn() + Sendable]')

    // A string literal where a cstr is wanted (ir/exp/literal.c)
    ErrorCStrNul = 1408,        // A string literal holding a NUL byte ('"ab\x00cd"') where a cstr is wanted: C would read it as 'ab', cutting the text short

    // A value stored in itself (ir/flowpath.c, pwStoreEscapes)
    ErrorSelfStore = 1409,      // A borrow of part of a value stored into that same value through a reference (a method's 'self', a '&mut' parameter): the value would hold a borrow of its own storage, which its owner may change or move

    // Parallel reductions: 'xs.parallel().sum()' (ir/exp/pareach.c, ir/exp/fncall.c)
    ErrorParReduce = 1410,      // A reduction ('sum', 'fold', 'findFirst') in a module that does not import the actors package its blocks run on; 'parallel()' asked of a source that cannot be cut (an iterator chain, a generator, a file, a channel) or of a number range; or a reduction asked of a parallel view held in a variable

    // The range notation (parser/parsefnflow.c, parser/parseexpr.c): '..=' runs through its end, '..<' stops before it
    ErrorRangeEllipsis = 1411,  // A range written '...', retired: 'a ..= b' runs through b, 'a ..< b' stops before it
    ErrorEachCompare = 1412,    // An 'each' over a comparison, 'each i in 0 < n', retired for the range notation ('0 ..< n', '0 ..= n', 'by -1' to count down)

    // Variants declared as a type (parser/parsetype.c, exp/cast.c)
    ErrorTypeVariant = 1413,    // A variant declared as a type, 'Ok(i32);', in an enum that has common fields (every variant of such an enum names what it holds: write it as a struct), or bound through a managed reference, whose contents cannot be lent

    // Match patterns name only the variant (ir/exp/cast.c)
    ErrorPatManaged = 1414,     // A match pattern written as a managed reference, '+Rc-mut Circle': the matched value supplies the reference, its region and its permission, so the pattern names the variant alone

    // A variant's construction (ir/exp/typelit.c, ir/exp/fncall.c)
    ErrorVariantBracket = 1415, // A variant constructed in square brackets, 'Some[5]', 'None[]', 'Some[i32][5]': it is constructed with parentheses, 'Some(5)', an empty one by its name alone, 'None', and brackets give type arguments only
    ErrorVariantEmptyCall = 1416, // An empty variant written with parentheses, 'Lamp.Red()': it is constructed by its name alone

    // A match covers every value it can be shown to, or ends in 'else' (ir/exp/if.c, parser/parsefnflow.c)
    ErrorMatchNotExhaustive = 1417, // A match whose cases do not cover every value of an enum or a bool, or are not shown to cover the values of any other type, and that has no 'else': the message names what is missing
    ErrorMatchUnreachable = 1418,   // A case or an 'else' of a match that can never run: every value it matches an earlier case matches already (a variant or a combination of columns named twice, a case after the cases cover everything)
    ErrorMatchColumn = 1419,        // A misuse of the columns of 'match a, b': '_' in a match of one value, a row with more or fewer patterns than the match has values, or a pattern that binds a variable in a column
    ErrorMatchUsing = 1423,         // A match with a 'using' pattern that does not end in 'else': what a function's pattern matches only running says, so the writer says the rest
    ErrorUsingForm = 1424,          // A 'using' pattern written other than 'case let x using f(args)', 'case using f(args)' or 'let x using f(args) = value' (not a call, a binding in a column, a binding outside 'if' and let-else with no 'else'), or whose function gives neither an Option to bind nor a bool to test

    // A type that gets its memory from a region (ir/types/struct.c, ir/exp/typelit.c)
    ErrorRegionMark = 1420, // A type declaring CarriesRegion that declares no init, or an init whose last parameter is not 'region *MemRegion'
    ErrorRegionNew = 1421,  // An allocation in a region, 'new a[T](...)', written other than with the type, or 'mut' or 'imm' and the type, in its brackets ('imm' where the region declares no 'allocImm' included), or as a 'trynew'
    ErrorRegionHead = 1422, // An allocation 'new a[T](...)' whose head 'a' is a value that is not a region: a struct whose first field is a public '*MemRegion'

    // An enum under the collection rule (ir/reshape.c, ir/flowpath.c, ir/flowloan.c)
    ErrorVariantReshape = 1425,     // A call, or a store through another name, that could change which variant an enum holds while a reference narrowed into one of its variants, through a path other references share, is still to be used
    ErrorRegionHook = 1427,         // A function stored into a MemRegion's allocFn, resizeFn, releaseFn or sizeFn that runs an include-file function with an '@reshapes' record (ir/shapeinfer.c, shapeHookRecordCheck)
    ErrorShapeStore = 1426,        // A store through another name that replaces a shape-changing value whole (a list, a string, an owner such as a 'Uni'), or an element of one that owns something, while a borrow into it, through a path other references share, is still to be used

    // What a collector reaches in memory a type points to (ir/types/struct.c, region.c)
    ErrorGcTraceElementsShape = 1440,  // A type declaring GcTraceElements whose 'gcTraceElements' is not 'fn gcTraceElements(self: &mut) I', I a cursor declaring 'is Iterator[&mut E]' with E a sized type
    ErrorTraceRoot = 1441,  // A local, parameter, or value of a traced region, of a type that needs tracing and cannot be traced
    ErrorTraceKey = 1442,   // A type argument that holds a traced reference, of a GcTraceElements type whose gcTraceElements does not reach it: a Dict's key, which a collector that moved it would leave hashed where it was

    // An actor's own collector (ir/types/region.c, ir/exp/pareach.c, ir/exp/typelit.c)
    ErrorActorLocalUse = 1443,  // 'ActorLocal' declared by a type that is not a traced region ref
    ErrorActorGcPiece = 1444,   // An allocation in an actor's region from a 'parallel each' body: the passes run at the same time and hold no writable path to the actor's region

    // Flow typing and let-else (ir/exp/narrow.c, ir/exp/if.c)
    ErrorNarrowStale = 1460,    // A member of one variant named on a name that was narrowed to it and has since been changed: the message names the change
    ErrorNarrowLoop = 1461,     // A name narrowed to a variant from before a loop, used in the loop, which changes it later and comes back to the use
    ErrorLetElse = 1462,        // The 'else' of 'let Ok(n) = r else ...' can fall through to the binding: every path through it must leave, by 'return', 'break', 'continue', a call that does not return, or an 'if' or 'match' with an 'else' each of whose blocks leaves. Pointed at where a path goes on

    // Trait patterns on a closed family (ir/exp/cast.c)
    ErrorPatTrait = 1470,       // A trait named as a pattern where the matched value is not an enum: an open trait cannot say which values comply with another trait, so only a concrete type can be narrowed to
    ErrorPatTraitNone = 1471,   // A trait pattern that no variant of the matched enum complies with: it can never match
    ErrorPatTraitBind = 1472,   // A trait pattern that binds a virtual reference where the matched value is no borrowed reference (a value, an owner), or where the pattern is written as a plain reference

    // A 'parallel each' over a zip (ir/exp/pareach.c)
    ErrorParSources = 1480,     // The sources of a zip a 'parallel each' walks lend from the same buffer while the loop changes what they lend: two passes could write the same part at once
    ErrorParRoot = 1481,        // A 'parallel each' that changes the items of a source (mutItems, mutArrays, mutChunks, a '&mut' slice, in the header or in a zip) lends them from something that is not exclusive: reached through a '&mut' or '&' reference (a parameter, 'self'), a shared owner (an Rc) or a global, which could have another name while the passes run

    // A '&uni' field seen through a shared path (ir/exp/fncall.c)
    ErrorUniShared = 1490,      // A field, array element or tuple element that is a '&uni' reference, read, lent or written through a '&', a '&mut', a virtual reference or an owner that is not 'uni' on the way to it: it could be another name for what holds it, and the 'uni' reference would be reached by both

    // The marker 'ShapeKeeping' on a virtual reference (ir/shapeinfer.c, ir/types/fnsig.c, ir/types/struct.c)
    ErrorNotShapeKeeping = 1500,    // A value made a virtual reference marked '+ ShapeKeeping' whose method reshapes a shape-changing value (a list, a string) it reaches through a shared mutable path: a '&mut' parameter, or a variable it borrows or holds by reference
    ErrorShapeKeepingDeclared = 1501, // A type declaring ShapeKeeping: the compiler finds it from the methods a virtual reference marked '+ ShapeKeeping' dispatches to, where the value becomes one

    // 'as' between references (ir/exp/cast.c)
    ErrorCastPerm = 1502,       // 'as' from one reference to another whose permission is not the same as the source's or a supertype of it (the coercions a type check allows), or whose region is neither the source's nor a borrow (a borrow made an owner, one region's owner made another's): between references permission and region change only as a coercion would, and anything else needs 'trust', which does not lift the refusal yet

    // The calling convention of a function reference (ir/types/fnsig.c)
    ErrorFnRefConv = 1503,      // A function reference given where one marked for the other calling convention is wanted: a C-named function's '&fn @c (...)' where a Cone function's '&fn (...)' is wanted, or the reverse. Neither converts to the other, so the mismatch is refused where it is written and never becomes a call that passes its values wrongly

    // A callable's by-value parameter or result (ir/types/fnsig.c)
    ErrorFnRefByValue = 1506,   // A callable given where a signature is wanted that differs from it in a parameter or the result held by value that is not one layout: a variant for its enum (`&mk` returning `Shape.Circle` as `&fn(n: i32) Shape`, `&area` taking `Shape` as `&fn(s: Shape.Circle) i32`) or the reverse. The same on every route a callable meets a signature by: a function reference, a callable `&<fn`, `Uni[fn(sig)]`, a generic's `fn(sig)` constraint, a trait's method (a virtual reference, a generic bound, `is`) and a module trait's function. A call through the wanted signature would pass or read the value as another, and no cast converts it, so it is refused where it is written and a wrapper function converts

    // A virtual reference that may write sees each field at exactly the trait's type (ir/types/fnsig.c, ir/types/reference.c)
    // A global's type must be Shareable (ir/stmt/vardcl.c)
    ErrorGlobalShare = 1626,    // A module global that several threads could reach at once: a plain 'var' that is not an atomic or a lock type and not '@threadlocal' or '@workgroup', or a 'let' whose type is not Shareable (it holds a counted owner whose count is not atomic, a traced reference, or a reference that writes through a shared path). A function's own 'static var' is a global too and is judged the same. Row 970 (WI shareable-globals, rule 3): a plain 'var' of an enum is refused whatever its variants hold, because its tag is written by a plain '=' that no synchronized operation reaches (a lazy slot is 'let slot: Arc[Mutex, Option[T]]' set in 'init', or '@threadlocal'); a 'let' field of a 'var' struct global is judged as a 'let' global is; and a whole-value '=' (or swap) into a 'var' global outside the module's 'init' is refused at the store (one error per problem: not where the declaration is itself refused)
    ErrorVtableField = 1504,   // A struct viewed as a trait behind a virtual reference that may write (`&<mut`, `&<uni`, `Uni[Trait]`) whose field the trait requires has a narrower type than the trait gives it (a `Shape.Circle` where the trait says `Shape`): a store through the trait would leave a value of another type in the field

    // 'mut' on an owner of a region with one owner per value (ir/types/permission.c)
    ErrorSoleOwnerMut = 1507,   // 'mut' written on a reference of a region declaring 'Move' (`Uni[mut, T]`, `Uni[mut, T](...)`, a `Uni[mut, Trait]`): 'mut' is shared mutable, and a region whose values have one owner shares nothing, so the permission means nothing on it. `Uni[T]` is the normal spelling; `imm` stays legal as a promise the value never changes

    ErrorDclWord = 1508,        // 'imm' or 'mut' where a declaration's word is expected (`imm n = 3;`, `mut n i32;`, `pub imm id i32`, `fn f(mut self)`, `case imm x Some`): they are the permissions of a reference, and a declaration starts with 'let' (a name that never changes) or 'var' (a name that may be given a new value). The word is read as the one that replaces it, so the declaration is checked as written

    // 1509 was ErrorAndAnd, '&&' refused between two operands; '&&' is now the logical and

    // A block's last line and its value (parser/parsefnflow.c parseTailCheck; ir/exp/closure.c closureContextTail)
    ErrorTailSemi = 1510,       // A block whose value is used (a function that returns a value, a block after '=', as an argument or operand or after 'return', the last line of a block whose own value is used, an 'if' or 'match' arm in such a place) ends its last line, an expression or a statement that ends in a block, in ';'. A ';' delimits statements, so the block ends in an empty statement, which has no value: the ';' is left off where the value is used. The ';' is not the author's to keep whatever the line's type is, so a line that gives no value is refused as well. Pointed at the ';'
    ErrorTailOpen = 1511,       // A block whose value is not used (a function that returns nothing, an 'if' or 'match' used as a statement, a loop body, a closure's that returns nothing) ends its last line, an expression, with no ';'. The ';' is kept wherever the value is not used, whatever the line's type is: `print <- "hi"` ending a function that returns nothing is refused. The rule depends on where the block stands and never on the last line's type. Pointed at the line

    // A binary or octal literal that is malformed (parser/lexer.c lexScanNumber)
    ErrorRadixDigit = 1512,     // A binary or octal literal with no digit after its prefix (`0b`, `0o`, `0b_`) or with a digit its radix does not have (`0b2`, `0o8`): 'b' takes 0 and 1 and 'o' takes 0 to 7. Pointed at the digit that is wrong, or at the prefix's letter when there is none. Hex is not held to this rule: `0x` is read as zero
    ErrorRadixFloat = 1513,     // A binary or octal literal written with a fraction, an exponent or a float suffix (`0b1.0`, `0o7e2`, `0b1f32`): it is a whole number. Pointed at the '.', the 'e' or 'p', or the suffix. A '.' before a name is the call of a method (`0b101.abs`) and a '..' is the range. Also a decimal literal's 'p' exponent (`1p3`): 'p' is a hexadecimal literal's, a decimal one writes 'e'

    // A range written with a bare '..' between a start and an end (parser/parseexpr.c, parser/parsefnflow.c)
    ErrorRangeBare = 1515,      // `a .. b` or `..b` in an index, `a .. b` in a case pattern or an `each`: '..' before an end does not say whether the end is included, so it is refused. '..=' includes the end and '..<' stops before it. Pointed at the '..'. Not refused where no end follows (`s[a..]` runs to the end, `s[..]` is the whole), since there is no end to include or leave out

    // Several targets and the values they take apart (ir/exp/assign.c, parser/parsefnflow.c)
    ErrorTargetCount = 1516,    // Two or more targets given a number of values that is not theirs: `a, b = 1, 2, 3`, `let q, r = f()` where `f` gives three values, `a, b, c = 1, 2`. Each target takes exactly one value, and a target for a value the code does not want is written `_`. Pointed at the values
    ErrorOneTarget = 1517,      // One target that is not a tuple given a list of values: `x = 1, 2, 3` where `x` is an `i32`. A single target takes the whole value it is given, so it is refused unless its type is that tuple; the values are taken apart with a target for each (`a, b, c = 1, 2, 3`), `_` for each unwanted one. Pointed at the values
    ErrorDestructForm = 1518,   // A declaration of several names that is not written `let a, b = values;`: no `=` after the names (`let a, b;`), a type written on `_` (`let _: i32, b = f()`), or the names followed by `else` or `using`. The names take their values apart from what follows the `=`. Pointed at the names

    // A construction is a type's name with parentheses (ir/exp/fncall.c)
    ErrorNewNotRegion = 1519,   // `new` written before a type, `Point(1, 2)`, `List[i32]()`, `Rc[mut, Node](1)`: `new` takes a dynamic region, a value such as an arena, `new a[Node](1)`. A type's value is made by writing its name with parentheses, `Point(1, 2)`, whatever region it is allocated in. Pointed at the `new`

    // A pattern that binds names the variant and puts one name in its parentheses, after 'let' or 'var' (parser/parsefnflow.c parseBindVarDcl)
    ErrorPatBindCount = 1520,   // A variant pattern whose parentheses hold no name or several (`case let Some()`, `case let Response(head, body)`, `if let Pair(a, b) = p`): a variant takes exactly one binding name and is never read by position. To take a struct variant apart, bind it whole and name its fields. Pointed at the variant
    ErrorPatBindNested = 1521,  // A variant pattern whose parentheses hold something other than one name (`case let Some(Ok(x))`, `case let Some(3)`, `case let Wrapper(f(x))`): patterns do not nest, and a value does not go in the parentheses. Pointed at what is written in them
    ErrorPatBindForm = 1522,    // A binding in a pattern, after `case let`, `if let`, `else if let` or a statement `let`, that is neither a variant with its one name in parentheses (`Some(n)`) nor a function's pattern (`rest using prefix("GET ")`): a name written before the variant, a variant with no parentheses, or a `let` that declares a name, or several (`let a, b = f() else`), and then has an `else`. Pointed at what is written
    ErrorFldListForm = 1523,    // A field list, `x.(a, b)`, holding something that is not a field's name or a tuple element's number (`x.(a + 1)`, `x.()`), mixing names and numbers, or naming a tuple's element by name or a struct's field by number. Pointed at the entry
    ErrorFldListDup = 1524,     // A field list naming the same field twice (`x.(a, a)`): each field is taken once. Pointed at the second
    ErrorFldListUnknown = 1525, // A field list naming something the value has not: a name that is not a field of the struct (the message lists the fields), a field the struct holds through another, or a tuple element past the end. Pointed at the entry
    ErrorFldListFinal = 1526,   // A field list taking apart a value whose type has a finalizer: the finalizer needs all of the value, so it cannot be taken apart, in or outside the type's module. Its fields are read through a borrow, or the whole value moved. Pointed at the list
    ErrorFldListType = 1527,    // A field list on a value that has no fields to name (a number, an array, a function), which includes a generic's body instantiated with such a type. Pointed at the list
    ErrorQuesOperand = 1528,    // `x?` where `x` is neither a Result nor an Option (a reference to one included: `?` takes the value). Pointed at the '?'
    ErrorQuesReturn = 1529,     // `x?` in a function that returns no Result (for a Result) or no Option (for an Option) for the failure to go to, the message naming what it returns; in a closure whose return type is not written; in a generator. `x.unwrap()` or `x.expect("why")` trusts the value instead. Pointed at the '?'
    ErrorQuesConvert = 1530,    // `x?` on a Result whose error type the function's error type cannot take: they are not the same, the destination declares no `from` taking it, and no variant of the destination holds it. Pointed at the '?'
    ErrorQuesAmbiguous = 1531,  // `x?` on a Result whose error the function's error enum could wrap in two or more variants that each hold that type, and no `from` takes it: which is meant is the programmer's to say, with an `overload from`. The message names two of them. Pointed at the '?'
    ErrorMainResult = 1532,     // A `main` returning `Result[T, E]` that does not meet core's `Error` and has no `report()` giving text for the program to print the error with when `main` fails. Pointed at the return type
    ErrorTryType = 1536,        // A `try` block wanted as no Result or Option whose type cannot be read off it: its `?`s fail with different error types, or it has no `?`, so neither the error type nor the kind is known. The message asks for the type, `let r: Result[i32, E] = try {...}`. Pointed at the `try`
    ErrorTryMix = 1537,         // A `?` in a `try` block taking an Option where another `?` of the block, or the type the block is wanted as, is a Result, or the reverse. The message names `okOr(error)` and `ok()`, which convert one into the other. Pointed at the '?'
    ErrorLifecycleNamed = 1540, // A module's `init` or `final` named in an expression, by its bare name in its own module or by a path from another: called, borrowed or otherwise used. The program runs each once, so a use would run it a second time. Folding one is ErrorBadFold. Pointed at the name

    // SIMD vectors, Vector[T, N]
    ErrorVectorArgs = 1552,     // `Vector` written without its lane type and number of lanes, or with others: it is `Vector[T, N]`. Pointed at the type
    ErrorVectorElem = 1553,     // A vector's lane type that is no integer, float or bool type (a struct, a char, a reference). Pointed at the lane type
    ErrorVectorLanes = 1554,    // A vector's number of lanes that is no integer literal from 1 through 64. Pointed at the count
    ErrorVectorMixed = 1555,    // Lanes of different types or counts in one operation, or a number of another type beside a vector, with no `.from` to convert them. The message names the conversion. Pointed at the operation
    ErrorVectorMask = 1556,     // A mask (`Vector[bool, N]`) used as numbers: arithmetic or an ordering on it, or beside a vector of numbers. Pointed at the operation
    ErrorVectorIndex = 1557,    // A lane of a vector borrowed or sliced, or a mask's lane written (a mask's lane is read, not a place). Pointed at the index
    ErrorVectorFrom = 1558,     // `.from`, a vector's contents or `select` given a value of a type they do not convert or take. Pointed at the value
    ErrorVectorPick = 1559,     // A vector's lane picked that it has not: a position past its last lane (`v.(5)` of four), a lane name it has not (`v.w` of three lanes, `v.x` of a vector over four lanes, a name that is not x, y, z or w), or a pick or `join` whose result would be wider than 64 lanes. Pointed at the position or name
    ErrorVectorSlice = 1560,    // A vector `load` or `store` of a mask, which has no memory form; a mask is loaded as numbers and compared. Pointed at the call
    ErrorOptionLogic = 1561,    // An Option or Result as the RIGHT operand of a bool's `||` or `&&`: a bool's operators take a bool, and an Option or Result converts to bool only in a condition and under `!`. Pointed at the operand
    ErrorMacroAwait = 1562,     // A compound assignment through a macro method, `x += await f()`, or the right operand of a macro method's `||` or `&&`, `opt || await f()`, that holds an `await`: the operand is substituted into the macro's body, where the wait cannot be cut. Pointed at the operand
    ErrorMacroMixedSet = 1563,  // A macro and a function declared under one name in one scope or one type: a set of same-named declarations holds all macros or all functions. Pointed at the later declaration, and again at the earlier
    ErrorNoLogicMethod = 1564,  // `||` or `&&` written with a left operand whose type declares no `||`/`&&` (a number, a pointer, a struct without them): they are methods of the left operand's type, and bool, Option and Result have them. Pointed at the left operand
    ErrorEachBorrowPerm = 1566, // An 'each' source written '&mut src' or '&uni src' whose type walks through an 'iter' that lends '&' only (a Deque, a Set, a Dict): there are no items to change in place, so the permission written cannot be given. Pointed at the source
    ErrorEachBehindBorrow = 1567, // An 'each' over a source reached through a borrow (a reference, a field of one, a slice) whose items move: a plain 'each' hands out each item as `let x = item` would, which a borrow cannot give up. Names the borrow to write, `&l` or `&*r`. Pointed at the source
    ErrorEachNoDrain = 1568,    // An 'each' over an owned array whose items move: no cursor consumes a fixed array yet. Pointed at the source
    ErrorActorTraitMember = 1569, // What an 'actor trait' may not hold, or a form of it not built: a field, a 'fn', a behaviour with a body, a behaviour that is not 'pub' or has no 'self', a static, a macro, an 'is' or 'extends', a type parameter. Pointed at the member
    ErrorActorTraitConform = 1570, // An actor handle converted to an actor trait's handle where the actor does not conform: a behaviour of the trait it lacks, declares without 'pub' or with other parameter or return types. Names each. Pointed at the value converted
    ErrorAtomicPlainWrite = 1571, // A plain write (assignment or swap) of an atomic value, or of a value holding one inline, through a reference that is not 'uni' ('&mut', 'Rc[mut, T]', a borrow of any other permission): another thread may be changing it atomically. Pointed at the place written
    ErrorEnrichFinalSkipped = 1572, // A value of an enrichment (a type that 'extends' a base) declaring its own 'final', handed on by value as its base or as a sibling without that 'final': a copy, a move or an owning reference (Uni, Rc) converted would be dropped as the target, so the 'final' would never run. Names the enrichment and the target. A borrowed reference is not refused. Pointed at the value converted
    ErrorMetaIf = 1573,         // A '#if' chain malformed or misplaced: an '#elif' or '#else' with no '#if' before it, an '#elif' after the '#else', a second '#else', a '#if' giving a value with no '#else', or a condition's own punctuation missing ('#defined("NAME"' with no ')', a '(' never closed). Pointed at the word
    ErrorMetaFact = 1574,       // A '#if' condition that names a fact outside the closed vocabulary (#os, #arch, #debug, #defined, #define), or uses one wrongly: a member the fact has not ('#os == .window'), a member of another fact, a comparison of unlike kinds, '#defined' of something that is not a string literal, a fact read outside a '#if' condition, a condition that is not a bool. Pointed at the word
    ErrorDefaultField = 1575,   // A struct declaring Default and writing no 'init' has a field with no declared default ('= value') whose type is not Default, so the compiler has nothing to construct it with in 'T()'. Pointed at the field
    ErrorDefaultInit = 1578,    // A struct declaring Default and writing an 'init' has none that can be called with no arguments, so 'T()' is not a construction. Pointed at the struct
    ErrorEqField = 1576,        // A struct declaring Eq with no '==' of its own has a field whose type has no '==' against itself, so the compiler has nothing to compare for it. Pointed at the field
    ErrorCloneField = 1577,     // A struct declaring Clone with no 'clone' of its own has a field whose type is neither Copy nor Clone, so the compiler has nothing to duplicate it with. Pointed at the field
    ErrorNoText = 1579,        // A value sent as text to a text receiver (a String, a writer, the console, a trace message) whose type has no `toText(self: &, out: &uni TextOut)` to write itself with. Names the type and the method. Pointed at the value
    ErrorLitFieldType = 1588,  // A struct or variant literal's value (by position or by name) whose type does not convert to its field's (an actor made in place converts to an actor trait there; a string literal is not lent as a temporary)
    ErrorMetaMixFact = 1581,   // A '#if' chain in a generic type's braces or a generic function's body that asks about a fact of the build in one condition and about a type in another (or in the same): the include file keeps such a chain whole and each importer reads the build's facts again, so a field or method could exist in a package's object and not in its importer. Pointed at the first condition that asks about a type
    ErrorInterpBrace = 1586,   // A brace of an interpolated string `$"..."` that breaks its rule: an open brace no close brace closes, a close brace with no open one before it, or braces with nothing between them. A brace in the text is `{{` or `}}`. Pointed at the brace
    ErrorInterpExpr = 1587,    // The text between an interpolation's braces is not one expression: something is left over after it (`{a; b}`). Pointed at the first token the expression does not take
    ErrorMetaTypeFact = 1580,   // A '#if' that asks what a type is (T is Float, T == i32) where it cannot be decided: outside a generic function or type or about a name that is no type parameter, at a module's level or in an 'extern' block, or around anything in a generic type's body but fields and methods. Pointed at the condition or the member
    ErrorMetaEach = 1582,       // A '#each' header malformed: no '#name' to bind, no 'in', or no list after it (a '[' list of values, a '(' list of types, or a meta constant); a list item that cannot be read; a body that is no block. Pointed at the word
    ErrorMetaEachPlace = 1583,  // A '#each' where this step does not build it: at a module's level, in a type's braces, in an 'extern' block or in expression position. It repeats statements in a function body; generating declarations waits for generated names. Pointed at the word
    ErrorMetaQuota = 1584,      // A '#each' (with the '#each's it holds) that would run more passes than the step quota allows (--meta-steps, 10000 by default). Names the loop whose pass went over, and the pass. Pointed at the loop
    ErrorMetaVar = 1585,        // A meta variable misused: '#name' not declared where it stands, a 'let' given a new value, a '#each' variable assigned, an integer expected of something else, a list used as a value or a value as a list, a meta declaration outside a function body. Pointed at the word
    ErrorMetaFields = 1589,   // A '#each #f in #fields(T)' or a description of '#f' misused: the header malformed, the type named not a generic's type parameter, '#f' used bare rather than as '#f.name', '#f.type', '#f.region', '#f.perm', '#f.pub', '#f.offset' or the splice 'val.#f', a property that is not one, or '#f.attrs' (field attributes are not built); or a '#size' or '#align' not written '#size(T)'. Pointed at the word
    ErrorInstanceUnrecorded = 1599, // A generic module's instance the package's include file cannot record (no bare spelling in '__uses', or made in a submodule's file) where the generic declares an 'init' or 'final': refused, since its setup would never run in a program that does not name it. Pointed at the instance
    ErrorMetaLayoutConst = 1593, // A '#size(T)' or '#align(T)' used where the front end needs the number itself: the condition of a '#if', an array length, a 'const' initializer. They are the code generator's constants, so the use is refused until the front end computes layouts. Pointed at the question
    ErrorMetaLayout = 1592,   // A layout fact ('#size(T)', '#align(T)', or '#f.type is Copy' or 'is Move') asked of a type whose layout is still in flight: refused rather than answered by the order the declarations are laid out in, naming the by-value cycle where there is one. Pointed at the question
    ErrorMetaFieldsPrivate = 1591, // A '#fields(T)' of a type with a private field the reflecting code cannot see and the type has not opted in with '@reflect': refused, not listed without it. Pointed at the loop, inside the generic's instance
    ErrorMetaGenName = 1595,    // A generated member's name misused: '#name(...)' malformed (a string literal and the loop's '#f', one of each, in either order), a '#f' or '#name' naming a member outside a '#each #f in #fields(T)' in a generic struct's braces, or a generated member where this step does not build one (a nested loop, a '#if' on a type inside the loop, a static, a macro or an alias). Pointed at the word
    ErrorEmbed = 1660,          // A '#embed' that cannot be read: its argument is not a string literal, the path is absolute or climbs out of the declaring file's folder ('..'), or the file is missing or unreadable. Pointed at the word
    ErrorEmbedUtf8 = 1661,      // A '#embed' file used as text ('&str') whose bytes are not valid UTF-8, naming the byte offset of the first bad one. Read as bytes ('&#embed(...)', an '&Array[u8]') it is not checked. Pointed at the '#embed'
    ErrorMetaEachArg = 1602,   // A '#each #f in #fields(T)' among a call's arguments whose block is not exactly one named argument '#f: value' (nothing named, a second argument, a missing value). Pointed at the word that breaks it
    ErrorMetaEachArgName = 1603, // A '#each #f in #fields(T)' among a call's arguments whose argument is named by a written name instead of the loop's '#f': that one name would be given once for every field. Pointed at the name
    ErrorMetaGenClash = 1596,  // Two members of an instance with one name, at least one generated by a '#each #f in #fields(T)' in a generic struct's braces (two fields whose names join to one word, or a generated member and a written one). Pointed at the loop, naming the name
    ErrorFieldsRebuild = 1622,  // A generic's code builds a value of a type argument from all its fields (a struct literal filled by '#each #f in #fields(T)') and the type has a private field, which only the module that declares the type may give a value to. Pointed at the value, naming the field and the type; ErrorNotPublic's case inside a generic instance
    ErrorAsTarget = 1594,      // 'as' onto a struct, an enum or a char from a type that is not a coercion to it (a variant as its enum is one), or to a writing borrow, an owner, or a borrow over types holding an owner, that no coercion would give (a variant's owner widened where it is sound aside): reinterpreting a value as such a type could forge a private field, a reference, a variant or a code point, so it needs 'trust', which does not lift the refusal yet
    ErrorConstChar = 1600,      // A constant converted to a char that is no code point: above 0x10FFFF, a surrogate, a negative, a float that cuts to none, or a NaN. At run time such a conversion gives U+FFFD, the replacement character; a constant is refused rather than folded to it. Pointed at the conversion
    ErrorSetupCycle = 1605,     // A module's setups (a 'let' global given a value that is not a constant) read one another round a cycle, so no order sets each before the one that reads it. The message names the globals round the cycle
    ErrorLoopTangled = 1607,    // A loop whose references rotate through more variables than the flow check can follow: the facts at its head were still changing after the check's limit of walks. The message says to keep fewer references rotating through the loop. The function's flow check stops at the loop
    ErrorSetupReadsInit = 1606, // A setup reads, directly or through the module's own functions, a global that the module's 'init' sets: setups run before 'init', so it holds nothing yet. The message names the global and the function that reads it
    ErrorWholeEnumMeth = 1604,  // An enum's variant (or the enum) viewed as a trait behind a virtual reference (`&<Trait`, `AnyError.from`, `?`) where the enum writes a method the trait requires over the whole enum (`self: &Two`): no variant has a copy of it, so none complies. The message names the method and says `self: &` makes the variants comply
    ErrorConstViaValue = 1620,  // A type's 'const' named through a value of the type, 'v.zero'. A constant belongs to the type, never to a value of it (Jon, 22 Sep: a name folds on a type, not on a field). The message gives the type form, 'Vec3.zero'
    ErrorConstPlace = 1621,     // A 'const' in a type body where it is not built: in a trait. The message says which
    ErrorFieldViaType = 1628,   // A field named through its type, 'Shade.count': a field belongs to a value of the type, so naming it through the type asks for a value nothing holds
    ErrorTruthOutsideCondition = 1629, // A value of a type with isTrue (a number, Option, Result, a user type) where a bool is wanted outside a condition: it is tested through isTrue only in an 'if' or 'while' condition and under '!'. Elsewhere write 'x.isTrue()' (for a number 'n != 0')
    ErrorGenNoEnd = 1634,       // A path of a generator that ends with a value ('yields T ends E') runs off the end of its body: each way out says how it ends, 'return value', or 'return' alone to stop without one
    ErrorEachEnd = 1635,        // The end of a walk handled wrongly: 'else let' on a loop that ends with no value (only an 'each' over a generator that ends with a value binds what it ran out with), or 'yield each src;' with no 'else' over such a source in a generator that itself declares 'ends', which would lose the source's end
    ErrorTrustPlace = 1630,     // 'trust' with nothing to cover: on a bodiless declaration that is not 'extern', on a trait, enum or variant as a whole, on a struct with no body, 'extern trust' with no block, on a function reference's type, or on the 'mod' line of a module of many files (a folder's or a described one)
    ErrorWriteCopy = 1633,      // A '&mut' or '&uni' borrow, or a '&mut self' method call, on the value of an assignment (`(b = Box(x)).refill()`): the value is a copy of what was stored, so a write lands on the copy, or for a type that moves corrupts the target's storage. The message says to write to the target
    ErrorTargetAttr = 1640,     // '@target' where it cannot be: on a method, a generic, an inline or intrinsic function, an anonymous one, or one with '@c'
    ErrorTargetFeature = 1641,  // A CPU feature that is not one of the known ones (sse4.1, ssse3, sse4.2, aes, pclmul, sha, fma, avx2) in '@target("...")' or 'mem.cpuHas', or an argument that is no constant string
    ErrorTargetNeeded = 1642,   // A call of an intrinsic that needs a CPU feature (mem.sha256rnds2, msg1, msg2: 'sha'), in a function whose '@target' does not name it
    ErrorHeldRecord = 1631,     // '@heldwrites', the record a generated include file keeps of a function body it leaves out, written anywhere but a generated include file (or without its number); or '@arenaheld', the record it keeps of a type its package allocates into an arena, written anywhere but a generated include file
    ErrorIncStale = 1632,       // A generated include file written before include files recorded what the held walk finds in a body they leave out (it carries no record version): the package is compiled again to write it anew
    ErrorMetaFieldsType = 1590,// A '#fields(T)' that cannot be answered for the type the generic was cloned for: T is no struct (a primitive, reference, enum or trait), or a field has no written permission or region for '#f.perm' or '#f.region' to describe. Pointed at the loop, inside the generic's instance
    ErrorUnioncDecl = 1650,    // A 'unionc', a C-style union, declared as something it cannot be: generic, a trait, opaque, extending or an enriched base, with 'is', 'use', 'init', 'final', field defaults or no members
    ErrorUnioncMember = 1651,  // A member of a 'unionc', a C-style union, that is not plain: a reference, slice, enum, vector, a type that moves or has a 'final', or one of no size
    ErrorImmIndexLends = 1654, // '&imm x[i]' calls '[]' and gives 'imm' only where the element is in the receiver's own block (a pointer field's storage): this type's '[]' may lend what the container does not own. Pointed at the index
    ErrorUnioncUse = 1652,     // A 'unionc', a C-style union, used as what records no member: built other than from one member named, 'is' or 'match', or taken apart by a field list
    ErrorBorrowOverload = 1653, // Two candidates of an overload name differ only in taking a value or a borrow of it
    ErrorAssocName = 1655,     // A constraint's 'Name = Type' where Name is no associated type of the trait (or the trait declares none), or one named twice. Pointed at the equality, naming the trait
    ErrorAssocOrder = 1656,    // A positional argument written after an associated type's 'Name = Type' in a trait's brackets: positionals come first. Pointed at the argument
    ErrorVtableKeeps = 1671,   // A type viewed as a trait behind a virtual reference (`&<Trait`, `Uni[Trait]`) whose method, with no lifetime named, may keep a borrowed parameter in a `self` that holds a borrow, where the trait's method does not say a call may keep it
    ErrorClosureMade = 1670,   // A closure's type called to construct one ('F(...)', 'Self(...)', 'Rc[F](...)'): its value is made only where its literal is written

    // Warnings
    WarnCode = 3000,
    WarnName = 3001,        // Unnecessary name
    // 3002 was WarnIndent, mixed tabs and spaces; indentation means nothing to the compiler
    // 3003 was WarnCopy, never raised; a value that owns something moves, and a duplicate of it is its .clone()
    WarnLoop = 3004,       // Infinite loop with no break
    // 3005 was WarnAwaitUnused, an awaited operation's answer thrown away; it is one case of WarnDiscard now
    WarnDiscard = 3006,    // A statement throws a value away that is a value of a type declared @mustUse (core's Result is), or the answer of an awaited operation; `_ = f();` says the drop is meant
    WarnIndexStar = 3007,  // `*x[i]` over an index through a type's `[]` that lends a borrow: `x[i]` is the element itself now, and the transitional `*` keeps its old meaning. Reported only under `--warn-index-star` until the cleanup is done. Pointed at the `*`
    WarnTextEffect = 3008, // An expression sent with `<-` to a receiver that has `wants` changes state (an assignment, an increment, a send, a `&mut` or `&uni` call): it does not run when `wants` says no. Pointed at the expression

    WarnLifetimeTie = 3009, // A function with a body and no lifetime named, whose signature ties a borrowed parameter to its result or to another parameter, while its body never returns that parameter's borrow nor stores it: its callers are held to a tie the body does not need. The message gives the signature that separates them. Pointed at the parameter
    WarnUnusedVar = 3010,   // A local `let` or `var` written as a statement that nothing ever reads: a variable only written to counts as unread. A name starting with `_` is exempt, as is any variable the compiler made. Reported only under `--warn-unused-var` until the packages and tests are cleaned of them. Pointed at the declaration
    WarnDocStray = 3011,    // A `///` doc comment that no declaration follows directly (a blank line, a statement, a plain comment, the end of a block or file comes first), or a `//!` module doc written after the module's first item. Pointed at the comment

    // Uncounted
    Uncounted = 9000,
};

// What ErrorTailSemi and ErrorTailOpen say, wherever they are reported
#define TailSemiMsg "This block gives no value because its last line ends in ';'. Remove the ';' to give the value."
#define TailOpenMsg "End this line with ';': nothing uses this block's value."

extern int errors;
// How many times a check passed over a node already reported bad, leaving what was
// written beside it unchecked, once an error stood. A function body that did so
// is not walked by flow, though it reported no error of its own.
extern int errorsPassedOver;
extern int warnings;
// Non-zero while code is checked as a trial (below): a diagnostic is counted and
// not printed
extern int errorSilent;

// A trial: code checked on a copy, to learn whether it checks, with its own
// diagnostics counted, not printed, and not kept (a closure's body under a guess
// at its permissions; the head of a region allocation). A declaration the trial
// reaches first is not the trial's: it exists whether or not the trial does, and
// is checked only once, so what it reports is the program's. The check opens a
// loud window (errorLoudBegin) around such a declaration, which prints and keeps
// what it reports.
typedef struct ErrorTrial {
    int errors, warnings;           // The counts at the start
    int loudErrors, loudWarnings;   // The loud ones counted before the start
    uint32_t mark, svmark;          // What the caller gave, and the mark outside
} ErrorTrial;

// Open a trial. 'mark' is the caller's tick of its own counter (errorTrialMark
// reads it back), so that it can tell what the trial itself made.
void errorTrialBegin(ErrorTrial *trial, uint32_t mark);
// Close it: the counts are what they were, plus what was reported loud. Answers
// whether the trial itself reported no error.
int errorTrialEnd(ErrorTrial *trial);
// The mark of the outermost trial open, meaningful only while errorSilent
extern uint32_t errorTrialMark;
// Open a loud window inside a trial; give what it answers to errorLoudEnd
int errorLoudBegin(void);
void errorLoudEnd(int saved);
// The errors counted, less those a loud window reported inside a trial: a count
// for a question about the code being checked alone
int errorsOwn(void);
// The source line of the n'th error reported at one, or NULL past the last
char *errorLine(size_t n);

// One pass of a '#each' (compiler/c/doc/phases/parse.md, "The meta layer"): the code of a pass is
// the loop's body read again with the loop's variable bound to one item, so an error in it reads like
// an error in the others. While a pass is being read, or its block is name-resolved, type checked or
// flow analysed, 'errorEachPass' is set, and each error says which pass of which loop it was in
typedef struct EachPass {
    struct EachPass *outer;     // The pass this loop is itself inside, or NULL
    struct INode *loop;         // A node positioned at the '#each' word
    uint32_t pass, npasses;     // This pass, counted from 1, of this many
    char *var;                  // The loop variable, '#x'
    char *item;                 // The item it stands for, as written
} EachPass;
extern EachPass *errorEachPass;

// Send an error message to stderr
void errorExit(int exitcode, const char *msg, ...);
void errorMsgNode(INode *node, int code, const char *msg, ...);
void errorMsgLex(int code, const char *msg, ...);
void errorMsgLexAfter(int code, const char *msg, ...);
struct Lexer;
void errorMsgPos(struct Lexer *lexer, char *pos, int code, const char *msg, ...);
void errorMsg(int code, const char *msg, ...);
void errorUnreachable(INode *node, const char *msg);
void errorSummary();
// --diag-format json: diagnostics go to stderr as JSON Lines (doc/diagnostics/json-format.md)
extern int errorDiagJson;
void errorDiagBegin(void);

// The explanations behind 'conec --explain N': one row for every code in this
// header, built into conec from compiler/c/doc/diagnostics/explain/*.md by
// tools/explain_gen.cmake. 'text' is NULL for a code with no explanation yet.
typedef struct ExplainEntry {
    int code;
    const char *name;
    const char *brief;
    const char *text;
} ExplainEntry;
extern const ExplainEntry explainTable[];
extern const int explainCount;
const ExplainEntry *explainFind(int code);
// Print what --explain prints for a code; returns 0, or ExitOpts if there is no such code
int explainPrint(int code);

#endif
