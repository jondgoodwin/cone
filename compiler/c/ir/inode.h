/** The INode interface underlying all IR nodes.
*
* All IR nodes begin with header fields that specify
* - Which specific node it is, and what node groups it belongs to
* - Node-specific flags distinguishing variations
* - Lexer position info, to improve the helpfulness of error messages
*
* All nodes can be channeled through helpful functions:
* - Dispatch for the semantic passes
* - Serializing the IR nodes (for diagnostic purposes)
*
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef inode_h
#define inode_h

#include "memory.h"

// All IR nodes begin with this header, mostly containing lexer data describing
// where in the source this structure came from (useful for error messages)
// - tag contains the NodeTags code
// - flags contains node-specific flags
// - instnode points to what triggered instancing, if not NULL
// - lexer contains -> url (filepath) and -> source
// - srcp points to start of source token
// - linep points to start of line that token begins on
// - linenbr is the source file's line number, starting with 1
#define INodeHdr \
    INode *instnode; \
    Lexer *lexer; \
    char *srcp; \
    char *linep; \
    uint32_t linenbr; \
    uint16_t tag; \
    uint16_t flags

// INode is a castable struct for all IR nodes.
typedef struct INode {
    INodeHdr;
} INode;

// Typed Node header, offering access to the node's type info
// - vtype is the value type for an expression (e.g., 'i32')
// Note: This header is here because we also need it for type nodes,
// as parser does not know if some nodes are types or value expressions
#define IExpNodeHdr \
    INodeHdr; \
    INode *vtype

// What a name table slot's node must share, whether a variable or a field: the table may hold
// either where a variable is expected, and varDclHook reads 'scope' through a VarDclNode.
// VarDclNode and FieldDclNode both begin with this, so the overlay is by construction.
#define DclScopeHdr \
    IExpNodeHdr; \
    Name *namesym; \
    uint16_t scope; \
    uint16_t index

// The four groups a node can belong to
typedef enum NodeGroup {
    StmtGroup,      // Statement nodes that return no value
    ExpGroup,       // Nodes that return a typed value
    TypeGroup,      // Nodes that define or refer to a type
    MetaGroup       // Generic, macro, metaconditional nodes
} NodeGroup;

// Easy checks on the kind of node it is. A tag names a node kind and nothing
// more: which group it belongs to, whether it declares a named item, and whether
// it is a type that carries methods are looked up in the tag table in inode.c.
// For every node but a name use the tag is the node's characteristic, so that
// table is the answer. A name use stands for whatever it names, so it answers
// for its declaration (nameUseGroup) and belongs to no group until it is bound
// to one; an unlowered instantiation of a generic type counts as a type
// (itypeIsGenericType). See inodeIsExp and its siblings in inode.c.
#define isExpNode(node) inodeIsExp((INode*)(node))
#define isTypeNode(node) inodeIsType((INode*)(node))
#define isMetaNode(node) inodeIsMeta((INode*)(node))
#define isNamedNode(node) inodeIsNamed((INode*)(node))
#define isMethodType(node) inodeIsMethodType((INode*)(node))
#define isNameUseNode(node) ((node)->tag == NameUseTag)

// A parameterless macro's name stands for the value its body expands to, but it
// is a meta node until type check performs that expansion. A position that
// decides by node kind whether a statement can give a value -- a block's final
// statement, a function's implicit return -- has to count the name as one, or
// it is rejected before it ever gets the chance to expand.
#define isExpOrMacroNode(node) (isExpNode(node) || nameUseNames((INode*)(node), MacroDclTag))

// All the possible tags for a node. The numbers are arbitrary and mean nothing:
// what a tag is -- its group, whether it declares a name, whether it carries
// methods -- is the tag table in inode.c, which needs a row for every tag here.
enum NodeTags {
    ProgramTag,

    // Lexer-only nodes that are *never* found in a program's IR.
    // KeywordTag exists for name table consistency
    KeywordTag,     // Keyword token (flags is the keyword's token type)

    // Untyped (Basic) nodes
    IntrinsicTag,   // Alternative to fndcl block for internal operations (e.g., add)
    ReturnTag,      // Return node
    BlockRetTag,    // Block "return" node. Injected by flow pass for de-aliasing.
    BreakTag,       // Break node
    ContinueTag,    // Continue node
    SwapTag,        // Swap operator
    ImportTag,      // import command
    ModUseTag,      // A module's standalone 'use': an enum's variants or a submodule's names folded in as module names

    // Parser-ambiguous nodes. A name use is an expression, a type or a meta
    // node according to the declaration name resolution binds it to, and is
    // asked rather than retagged (nameUseGroup); the other two are retagged
    // during name resolution when we finally know for sure
    NameUseTag,     // Name use node: stands for whatever its dclnode declares
    TupleTag,       // Tuple for tuple type or tuple literal
    StarTag,        // Could become pointer type or deref exp node

    // Named, non-type declaration nodes
    ModuleTag,      // Module namespace
    ModTraitTag,    // Module trait: the functions and globals a module conforming to it declares or takes
    FnDclTag,       // Function/method declaration
    FnOverloadDclTag, // Overloaded function/method declarations sharing one name
    VarDclTag,      // Variable declaration (global, local, parm)
    FieldDclTag,    // Field declaration in a struct, etc.
    ConstDclTag,    // Constant declaration
    AliasDclTag,    // A binding that stands for another declaration under a spelling of its own

    // Expression nodes (having value type - or sometimes nullType)
    NilLitTag,      // 'nil' literal (of void type)
    NullLitTag,     // 'null' literal (of the raw pointer type it is wanted as)
    ULitTag,        // Integer literal
    FLitTag,        // Float literal
    StringLitTag,   // String literal
    ArrayLitTag,    // Array literal
    TypeLitTag,     // Type literal
    VTupleTag,      // Value tuple (comma-separated values)
    AssignTag,      // Assignment expression
    FnCallTag,      // Function+method call or field access
    ArrIndexTag,    // Array index (FnCallNode)
    FldAccessTag,   // struct field (FnCallNode)
    SizeofTag,      // Sizeof a type (usize)
    CastTag,        // Cast exp to another type
    BorrowTag,      // & (address of) operator
    ArrayBorrowTag, // &[] borrow operator
    AllocateTag,    // + region-managed allocation
    DerefTag,       // * (pointed at) operator
    NotLogicTag,    // ! / not
    OrLogicTag,     // or
    AndLogicTag,    // and
    IsTag,          // ~~
    BlockTag,       // Block (list of statements)
    IfTag,          // if .. else if .. else statement
    RefCountTag,    // (injected) adds holders to a counted reference's count
    HollowTag,      // (injected) releases an owning reference whose referent, or an element of it, was moved out
    DropFlagTag,    // (injected) a release that runs only when a variable's drop flag says it holds that value
    TempTag,        // (injected) a temporary, finalized at the end of the statement that made it
    NamedValTag,    // Named value (e.g., for a struct literal)
    OfEntryTag,     // 'n of x', an entry on the right of '<-' (EntryNode, lowered at type check)
    FillEntryTag,   // 'fill x', an entry on the right of '<-' (EntryNode, lowered at type check)
    PairEntryTag,   // 'k: v', an entry on the right of '<-' (EntryNode, lowered at type check)
    EachEntryTag,   // 'each src' or 'each x in src ... yield v', an entry on the right of '<-' (EntryNode, lowered at type check)
    YieldEntryTag,  // the 'yield v' of an EachEntryTag's loop: the value appended each pass (EntryNode, lowered at type check)
    AwaitTag,       // 'await x': a seam in an actor's method, where it waits for x (AwaitNode)
    AwaitReplyTag,  // (injected) the envelope of a request an 'await' sends, made where the seam's id is (AwaitReplyNode)
    YieldTag,       // 'yield x': a generator's seam, where its body hands the caller a value and waits to be resumed (YieldNode)
    SelfActorTag,   // 'selfactor': the actor's own handle, lowered at type check (SelfActorNode)
    ClosureTag,     // 'fn (x: i32) [n = 0] { ... }' or 'x => x * 2': a closure literal, lowered at type check to a value of a hidden struct (ClosureNode)
    DestructTag,    // 'x.(a, b)': the named fields of a value (DestructNode); type check lowers it to field accesses where the value stays whole
    AbsenceTag,   // unique, unclonable node for absence of info

    // Unnamed type node
    FnSigTag,       // Also method, closure, behavior, co-routine, thread, ...
    ArrayTag,       // Also dynamic arrays? SOA?
    VectorTag,      // SIMD vector, 'Vector[T, N]' (VectorNode): a type that supports methods, lowered to LLVM's <N x T>
    RefTag,        // Reference (could become borrowtag/alloctag)
    ArrayRefTag,    // Borrowed array reference, the slice ref (could become arrborrow tag)
    VirtRefTag,     // Virtual reference
    ArrayDerefTag,  // De-referenced array reference (the slice itself)
    PtrTag,         // Pointer
    TTupleTag,      // Type tuple
    VoidTag,        // a type for "no value", such as no return values for a fn
    QuesTag,        // For "?": may be Option[T] or for allocnode
    BorrowRegTag,   // Borrowed region
    UnknownTag,     // unknown type - must be resolved before gen

    // Named type nodes
    EnumTag,        // Enumerated value

    // Named type nodes that support methods
    IntNbrTag,      // Integer
    UintNbrTag,     // Unsigned integer
    FloatNbrTag,    // Floating point number
    StructTag,      // struct or trait
    PermTag,

    // Meta group declarations
    MacroDclTag,    // Macro declaration
    GenVarDclTag,   // Generic variable declaration

    NodeTagCount    // How many tags there are: the size of inode.c's tag table
};

// *****************
// Node-specific flags
// *****************

// VarDclTag, FnDclTag and MacroDclTag flags
#define FlagMethFld   0x0001        // FnDcl, VarDcl, MacroDcl: Method or field (vs. static)
// 'extern': defined elsewhere, so no body or value here. The parser's word,
// read once by dclInfoJoin into DclExternal; the name is the module's to spell.
#define FlagExtern    0x0002        // FnDcl, VarDcl: 'extern', defined in another compiled unit
#define FlagInline    0x0008        // FnDcl: "inline" fn/method
#define FlagDerivedBody 0x0004      // FnDcl: an enum's '==' or 'hash' the compiler wrote over its variants' payloads (parseEnumSupply)
// A declaration written 'pub' is visible from outside the namespace that owns
// it; unmarked, it is private to that namespace. Set by the parser on whatever
// declaration the keyword precedes -- fn, variable, field, type, alias, const
// or macro -- and on an overload name by its candidates (fnOverloadDclAdd).
// 0x0200 is free of every block here: the declaration flags above stop at
// 0x0020 and the type flags skip it.
#define FlagPub       0x0200        // Any declaration: visible outside the namespace that owns it
// One copy shared by every instance of the thing that encloses the variable --
// every call of a function, every value of a type, every instantiation of a
// module -- rather than one copy each. Storage is a global either way; what the
// flag changes is that a local's storage is not an alloca and is not released
// when its block ends. 0x0400 is free as 0x0200 is.
#define FlagStatic    0x0400        // VarDcl: one copy shared across the enclosing thing's instances
// The variable of an 'each' over anything but a number range, a new one every pass that
// nothing can change; the refusal of a write to it says how to change the items instead.
// 0x0800 is free on a variable as 0x0200 and 0x0400 are.
#define FlagEachVar   0x0800        // VarDcl: a variable of an 'each' pass over a source (not a range)
// The variable a macro's expansion binds a plain parameter's argument to,
// '{ let a: T = arg; body }' (macroExpand): the parameter is evaluated once,
// and the refusal of a write to it says that one the macro writes must be
// 'lazy'. 0x0100 is free on a variable: the type flag that shares it is read
// on types alone.
#define FlagMacroBind 0x0100        // VarDcl: a macro's plain parameter, bound once by its expansion
// A name of a declaration of several, 'let q, r = divmod(7, 2);' (parseDestructDcl). The parser
// declares each name with no value, then the assignment that gives them their values, flagged
// FlagDestructAssign. A name is not hooked until that assignment's values are resolved, so a value
// cannot name a variable of the same declaration, and a name with no declared type takes the type
// of the value it is given. 0x2000 is free on a variable: it is a name use's FlagHollowOut.
#define FlagDestructDcl 0x2000      // VarDcl: a name of 'let a, b = values;', hooked and typed by its assignment
#define FlagDestructAssign 0x2000   // Assign: the assignment that declares the names before it ('let a, b = values;')
// A store of a variant over a name held by value, which narrows the name to it (narrow.h);
// the loan walk is told where (flowpath.c, pwNarrowName)
#define FlagNarrowAssigned 0x1000   // Assign: the name stored is narrowed to the variant

// A parameter of a callable bound written as a bare type parameter, 'fn(x: T) U':
// what an instance puts there holds real lifetimes, which a written '&P' does not
// (lifeBoundSigNamed). 0x0080 is free on a variable (0x4000 and 0x8000 are the
// type check's marks).
#define FlagBoundTypeParm 0x0080    // VarDcl: a callable bound's parameter, 'x: T'

// A macro's value parameter written 'a: lazy T': its argument is substituted
// whole wherever the parameter appears, rather than evaluated once
#define FlagLazy      0x0001        // GenVarDcl: a macro parameter marked 'lazy'
// A trait's associated type, 'type Cursor: Iterator[T];': a parameter of the
// trait that no use writes, whose argument the type meeting it says, by an
// alias it declares or by the shape of its methods (generic.c)
#define FlagAssocType 0x0002        // GenVarDcl: a trait's associated type
// 'Name = Type' among a trait's bracketed arguments: a constraint's equality
// on an associated type, after the positional arguments
#define FlagAssocEq   0x0002        // NamedVal: an associated type's equality

#define FlagGenMod    0x0001        // Module: Generate code for the module, if true
#define FlagModDcl    0x0002        // Module: a 'mod' declaration named it, rather than its filename

// An alias whose target is a type expression -- what 'alias' declares -- as
// against one a fold made, whose target is a member name the fold itself binds.
// It is the one alias with something of its own to name resolve and type check.
// 0x0002 because an alias already reads 0x0001 as FlagMethFld and 0x0200 as
// FlagPub; nothing reads 0x0002 on one.
#define FlagTypeAlias 0x0002        // AliasDcl: target is a type expression, not a folded member name
// The binding an import makes of the imported module's own name, and nothing
// but that: no fold has brought the same module in under the name as well. A
// module's imports are its dependencies, not its contents, so a module that
// extends this one does not take the binding [Jon 23 Sep]. 0x0004 because it is
// a type flag on a type, and an alias is not one; nothing reads 0x0004 on one.
#define FlagImportName 0x0004       // AliasDcl: an import's binding of its module's name, which 'extends' does not carry
// A binding a star clause made -- a wildcard 'use *', a module's 'extends', the
// implicit core import -- and so a name the module never wrote. Where two
// bindings of one declaration meet under one name, they are one binding only if
// one of them is this: a name the module's own source writes twice is an error
// [Jon 23 Sep] (modFoldBind). An enum's 'use' does not set it: 'use Colors;'
// names the enum, so what it binds is written. 0x0008 because it is FlagInline
// on a fn and a type flag on a type, and an alias is neither; nothing reads
// 0x0008 on one.
#define FlagUnlisted  0x0008        // AliasDcl: made by a star clause, not written as this name by the module

#define IsTagField    0x0010        // FieldNode: This field is the trait's discriminant tag
#define IsMixin       0x0020        // FieldNode: a placeholder for a base or a name of an 'is' list, vs. an instantiated field
                                    // (named for the retired 'mixin', whose machinery 'is' builds through)

#define FlagIndex     0x0001        // FnCall: arguments are an index in []
#define FlagBorrow    0x0002        // FnCall: part of a borrow chain
#define FlagVDisp     0x0004        // FnCall: a virtual dispatch function call
#define FlagLvalOp    0x0008        // FnCall: op requires an lval as object (a mutable ref)
#define FlagOpAssgn   0x0010        // FnCall: method is an operator assignment (e.g., +=)
// An operator application ('a * b', '-a', 'a++', 'a += b') and a member access by
// name ('p.sum()') build the same node shape, so only this records which the source
// actually wrote. Set by the three operator constructors in fncall.c, which are the
// only way an operator call is built. 0x0020 is free of every other block: it is
// IsMixin on a FieldDcl and SameSize among the type flags, and a FnCallNode -- also
// when retagged to FldAccess, ArrIndex or TypeLit -- stays in ExpGroup and is
// neither.
#define FlagOperator  0x0020        // FnCall: an operator application, not a named member access
// A macro method's body reaches its receiver's members through 'self', and its
// expansion puts the use site's own expression there. This records that the
// member access was written on 'self', which is what lets the expansion reach a
// private member exactly where the method it stands in for could. Set only by
// cloneFnCallNode, during a macro method's expansion.
#define FlagSelfRecv  0x0040        // FnCall: receiver was a macro method's 'self'
#define FlagEachFailed 0x8000       // FnCall: a '#each #f in #fields(T)' among its arguments failed when the call was cloned (and said why); the call is not checked further
// An index whose argument is a range, 'x[a..<b]', which a borrow makes a slice of
// part of an array. Its arguments are the start and, unless the range runs to
// the end ('x[a..]'), the end; FlagRangeIncl marks an end written with '..=',
// which includes it. Set only by the parser (parseIndexArgs). 0x0080 and 0x0100
// are free on a FnCall: FirstAssign is a name use's, and the type flags that
// use them are never read off an expression.
#define FlagRange     0x0080        // FnCall: index argument is a range
#define FlagRangeIncl 0x0100        // FnCall: the range's end is included ('..=')
// A literal written in brackets that a '+' allocation takes as its value,
// '+Rc-mut Node[1]'. The allocation is refused by allocateTypeCheck itself
// (ErrorPlusAlloc, naming 'Rc[mut, Node](...)'), so a struct's literal is
// not refused again as any other bracket construction is (ErrorStructBracket).
// Set by allocateTypeCheck. 0x0200 is a declaration's
// FlagPub, and a FnCall is no declaration.
#define FlagAllocValue 0x0200       // FnCall: a struct literal that is an allocation's value
// A construction, 'Point(1, 2)': a type's name with parentheses, or 'new a[T](1)'
// in a dynamic region. Set by the parser (parseNew) for 'new' and 'trynew', and by
// name resolution (fnCallConstructNameRes) on a call of a type, on the node
// holding the type and the arguments; type check keeps it
// on what the construction is lowered to: the struct's literal (TypeLitTag) for
// its implicit 'init', or a call of a declared 'init' that fills the value in
// place (FnCallTag), whose 'self' generation supplies (genlNew). 0x0800 because
// a FnCall's own flags stop below it and the type flags that use it are never
// read off an expression.
#define FlagNew       0x0800        // FnCall, TypeLit: a construction, 'T(...)'
// An allocation that may fail, 'trynew Rc[mut, Node](1)', set by the parser
// (parseNew) beside FlagNew. Name resolution hands the construction the
// resolved 'Option' in its methfld, which a construction has no other use for
// (allocateQuesNameRes), and type check takes it from there to type the
// allocation (typeLitNewCheck). 0x0400 is free on a FnCall: FlagPattern is a
// name use's and FlagStatic a variable's.
#define FlagTryNew    0x0400        // FnCall: a construction written 'trynew'
// A member access whose receiver has been type checked already, by
// fnCallMethodTypeArgs asking what the name before an index of numbers is. Its
// own check does not walk the receiver a second time, and clears this.
// 0x2000 is free on a FnCall: FlagHollowOut is a name use's.
// SHARES ITS BIT with FlagQuesProvisional (below), because a FnCall's 16 flag bits
// are all taken. They cannot meet: only a member access (a node with a methfld)
// is given this flag, and a '?' node has no methfld.
#define FlagRcvChecked 0x2000       // FnCall: the receiver (objfn) is already type checked
// A '?a' whose operand was a generic or macro parameter when name resolution met
// it, so that '?' could not yet be told to be an Option type or the refused
// spelling of an allocation (allocateQuesNameRes). The instance's clone
// substitutes the argument, and fnCallTypeCheck asks again then.
// SHARES ITS BIT with FlagRcvChecked (above), because a FnCall's 16 flag bits are
// all taken. They cannot meet: FlagRcvChecked is given only to a node with a
// methfld, and this node has none (allocateQuesNameRes asserts it where it sets
// this flag).
#define FlagQuesProvisional 0x2000  // FnCall: '?' over a parameter, to be told from a type once substituted
// A variant is constructed with parentheses, 'Some(5)', and an empty one by its name
// alone, 'None', 'Lamp.Red', 'None[i32]'; written in square brackets, 'Some[5]',
// it is refused. Both are built as the one literal, a FnCall with FlagIndex
// retagged TypeLit, and this marks the literal as written the new way, so
// typeLitTypeCheck refuses the other. Set by fnCallTypeCheck when a call of a
// variant, or a name that is one, is lowered to its literal. 0x4000 is free on a
// FnCall and a TypeLit: TypeChecking is a type declaration's, and a FnCall is not.
#define FlagCtorParen 0x4000        // FnCall, TypeLit: a variant's construction written with parentheses or by its bare name
// The last thing a value expression's suffixes made (parseSuffix) is the term
// itself, and a name that stands alone there -- 'Lamp.Red', 'None', 'None[i32]' --
// is an empty variant's construction when it names one, and a type otherwise.
// Where a type is written (after 'is', 'as', in a declaration's type, in a
// pattern) the parser does not set it, and the name stays a type. Cleared by
// fnCallTypeCheck on the FnCall; on a NameUse (0x0002 was ThreadBound, retired,
// and is read from no name use) it is left, and read by inodeTypeCheck alone.
// 0x1000 on a FnCall: FlagPartNoPrior is flow's, long after type check clears it.
#define FlagValueTermCall 0x1000    // FnCall: the last suffix of a value term, which may be an empty variant's construction
#define FlagValueTermName 0x0002    // NameUse: a value term that is this name alone, which may be an empty variant's construction
#define FlagInterpString 0x0008     // NameUse: the 'String' the parser wrote for an interpolated string `$"..."` met as a value; if no String is in scope, the diagnostic says what to import
#define FlagTextLowered 0x0010      // NameUse (the methfld of a `<-`): the text lowering has decided this send's `wants` guard (it made the send, or wrapped it in the guard), so type check does not guard it again

#define FlagLoop      0x0001        // Block: is a Loop block
// 'each' lowers to a 'while' whose body ends with the step that advances the loop
// variable, so a 'continue' inside the body would jump over it and the variable
// would never advance. This marks a loop block whose *last* statement is that
// synthesized step, which is what lets blockNameRes copy it ahead of every
// 'continue' that targets the block, and what lets the "break/continue must be
// last" rule ignore a step that displaced the 'continue' the reader wrote last.
// A flag rather than a pointer field, because cloneBlockNode memcpy's the flags
// and clones 'stmts', so a pointer would be left aimed into the original.
#define FlagLoopStep  0x0002        // Block: last statement is 'each's synthesized step
// An operator changing its operand in place is rewritten to a block, '{let tmp
// = &mut x; *tmp = *tmp + 1}' (fnCallOpAssgn, contentsLower), which was one
// statement as written: a temporary its operand's place is rooted in ('mk().n
// += 1', or the guard of '(&mut *p).n += 1', which holds a lock) lives to the
// block's end, not its first statement's, since the rest still reach it.
#define FlagKeepTemps 0x0004        // Block: its statements' temporaries die at its end
// The block an 'each' over anything but a numeric range is parsed to: the source
// in a hidden variable, then the loop block holding the reader's variables
// (declared without a value) and body. What the source is decides how the loop
// walks it, which only type check knows, so type check finishes the block
// (eachLower) before checking its statements.
#define FlagEach      0x0008        // Block: an 'each' whose loop type check has yet to build
// With FlagEach, a 'parallel each'. Once type check has built it (pareach.c) the flag stays: the body's rules
// are checked with it, and generation outlines the loop into a function the actors' workers run
#define FlagParallel  0x0010        // Block: a 'parallel each'
#define FlagParRange  0x0040        // Block: a parallel each over a number range (two hidden bounds, not a source)
#define FlagParIncl   0x0020        // Block: a parallel each over a number range, '<=': its last bound is the last number
// What a loop that has run out does, 'while c {...} else {...}' and 'each ... else {...}':
// the statements of its 'else', in a block that stands inside the loop at the place the
// loop is left, ending in the 'break' that gives the loop its value. The 'else' is
// written after the loop, so a 'break' or 'continue' in it belongs to the loop around
// this one: name resolution reads it with that loop as the innermost (blockNameRes).
// The 'break' ending it is aimed at the loop it leaves from the start (FlagBreakAimed).
#define FlagLoopElse  0x0100        // Block: the 'else' of the loop it stands in
// The block ends in ';' after an expression or a statement that ends in a block, so its
// last statement is an empty one and the block is void. The parser has judged whether
// that is where the ';' belongs (parseTailCheck); the flag is kept for a closure, whose
// return type is read off its paths: a closure that ends so returns nothing, and one
// whose last line has no ';' returns it (closureImplicitReturn)
#define FlagTailSemi  0x0080        // Block: its last statement is empty, after an expression or a block-ending statement
#define FlagTailOpen  0x0200        // Block: its last statement is an expression statement with no ';'
// The block 'x?' is parsed to (parsePropagate): 'x' in a hidden variable, its only
// statement. Whether 'x' is a Result or an Option, and what the function returns,
// only type check knows, so type check builds the rest (propagateLower) once the
// variable is checked, and clears the flag.
#define FlagPropagate 0x0400        // Block: a '?' whose test and early return type check has yet to build
// A 'try' block (parseTry): a '?' inside leaves it, not the function, by a 'break'
// aimed at it carrying the failure, and its last value is wrapped as the success
// (propagate.h). Kept through generation, where the block's own value joins its
// breaks' at its end.
#define FlagTry       0x0800        // Block: a 'try' block
// The block a compound assignment is rewritten to ('x += y', fnCallOpAssgn). Its
// value is what the store left in the place, which still holds it, as an
// assignment's value is: of a move type, it is no temporary (flowIsTemp)
#define FlagOpAssgnBlk 0x1000       // Block: a rewritten compound assignment
// With FlagEach, 'await each': the cursor is an async generator, each 'next' awaited
#define FlagEachAwait 0x2000        // Block: an 'await each'
// An 'each''s 'else let end {..}' (a block flagged FlagLoopElse): its first statement is the
// variable 'end', declared without a value, which eachLower gives what the walk ran out with
#define FlagElseEnd   0x4000        // Block: an 'else let'
// The 'return' appended to the body of a generator that ends with a value ('ends E'),
// where its last statement is no 'return' of its own: a body whose path reaches it
// never said how it ends (ifBodyRunsOff)
#define FlagGenFell   0x0002        // Return: a generator's appended end
#define FlagBreakAimed 0x0001       // Break: built with its loop in 'block', which name resolution keeps

#define FlagSuffix    0x0001        // Borrow: part of a borrow chain
// The dereference fnCallTypeCheck puts round a plain index lowered to a type's
// '[]' that lends a borrow: 'x[i]' is the place '*x.`[]`(i)', as an array's
// element is a place (fncall.md, "An index through a type's '[]' is a place")
#define FlagIndexPlace 0x0001       // Deref: injected over a '[]' call's borrow

#define FlagLockGive  0x0001        // DropFlag: a statement giving a lock's guard back at its borrow's last use

#define FlagQues      0x0001        // Alloc:  Does it return Option[T]?
// An allocation whose value is an array's contents, 'Rc[mut, Array[i32, 4]]()
// <- fill 0': the array literal is not made before 'alloc' and stored, but
// filled in place in the region's memory once it is had (genlallocref). Set by
// typeLitNewFilled. 0x0002 is free on an allocation: no type flag uses it.
#define FlagAllocFill 0x0002        // Alloc: its value, an array's contents, is filled in place

#define FlagUnkType   0x0001        // ULit: type is unspecified and may be converted to other number
// parsePrefix folds a unary minus into an integer literal by negating its value
// in place, two's complement, so '-1' and '18446744073709551615' hold the same
// bits. This records an odd number of folded minuses, which is what lets
// litCheckRange read the magnitude the source wrote.
#define FlagLitNeg    0x0002        // ULit: value is the negation of the digits written
// A character literal as written, 'x': a char that stands for a u8 where one is
// wanted and its value is ASCII (litAdoptCharAsByte). The parser sets it on the
// literal only; a char made any other way is never taken for a byte.
#define FlagCharLit   0x0004        // ULit: a character literal as written
// An integer literal no digits were written for: the value of an expression of
// untyped literals, folded where it was type checked (litFoldUntyped). 0x0008 is
// FlagMatchAny on a ULit.
#define FlagLitFolded 0x0010        // ULit: the value an expression of untyped integer literals came to

#define FlagFirstAssign 0x0080      // VarNameUse: assignment target held no prior value
// Flow's marks for drop flags (compiler/c/doc/phases/flow.md, "Drop flags"). A
// name use a value moves out of, or out through, is marked where the move
// happens, so that generation can record at run time that the variable no
// longer holds its value there, and the path walk can follow the move along
// each path. An assignment's target is marked when whether it holds an old
// value to release differs by path, and its variable's drop flag decides. The
// high bits because a name use's and a FnCall's own flags stop below 0x0800
// and neither carries type check's progress marks (inodeTypeCheck).
#define FlagMoveOut   0x1000        // NameUse: its variable's value moves out here
#define FlagHollowOut 0x2000        // NameUse: a value moves out through this variable, a sole owner, hollowing it
#define FlagDropTest  0x4000        // NameUse, FldAccess, ArrIndex as an assignment target: the drop flag says whether an old value is there
#define FlagPartNoPrior 0x1000      // FldAccess, ArrIndex as an assignment target: the variable it is part of holds no value
// A name reached through a namespace is written 'math3d.Point3', which parses as
// a member access and is collapsed into a single bound name use by fnCallNameRes.
// This flag is all that survives of the path, and it is all that is wanted: the
// two lowerings that put an implicit 'self' in front of a bare method or field
// name must not fire on a name the source qualified. 0x0001 is free on a name
// use -- the blocks it belongs to are the declaration flags and FnCall's, and a
// NameUseNode is neither.
#define FlagQualified 0x0001        // NameUse: reached through a namespace, not written bare
// A bare name at the root of a pattern -- 'Red' in 'case is Red', 'Circle' in
// 'case let &Circle(c)' -- is looked up in the enum of the value being matched
// before it is looked up lexically, and that value's type is known only at type
// check. So the parser marks the name (castPatternMark), name resolution leaves
// it unbound rather than reporting it when nothing lexical answers, and
// castPatternBind binds it at type check and clears the mark. 0x0400 because a
// pattern's root is a type use, and each lower bit is a type flag that some check
// reads off whatever type node it is holding; 0x0400 is read on a VarDcl only.
#define FlagPattern   0x0400        // NameUse: a pattern's bare root name, bound against the matched value first
// A variable of an enum's type named as the one variant it is known to hold (narrow.h):
// the use is typed as the variant, a prefix of the variable's own bytes, which
// generation reads where it loads the variable. 0x0800 is free on a name use.
#define FlagNarrowed  0x0800        // NameUse: typed as one variant of the enum its variable is declared as
// The member of a splice 'val.#f' of a '#each #f in #fields(T)' (fieldEachSplice): the field the loop described, which
// '@reflect' on the type opens to this reflecting code. Plain 'val.name' never carries it. 0x0040 is free on a name use.
#define FlagSplice    0x0040        // NameUse: the member of a '#f' splice
// The name at the head of a generic's type argument as the instance copied it into the generic's body ('T' given
// as 'Two' becomes a copy of 'Two', still standing where the instance was written). A construction of it
// ('T(x)') keeps its own place in the generic, not the copy's (fnCallMarkConstruction). Set by cloneNode only.
// 0x0100 is free on a name use.
#define FlagInstArg   0x0100        // NameUse: head of a type argument copied into a generic's body
// The member of a field read the compiler built to walk one of core's cursors as a counted loop (each, parallel each),
// which reaches the private 'items', 'pos' and 'size' of the '&uni' cursors. No source carries it. 0x0020 is free on
// a name use.
#define FlagCursorField 0x0020      // NameUse: a cursor's field, read by the loop the compiler built
// The hidden variable an arm of a match on a place binds from: the matched value
// copied or moved into it as the arm begins (parseBoundMatch). Where the arm binds a
// payload that is plain data, it holds the variant alone (castBindProject), so the
// place is not moved from.
#define FlagMatchArm  0x1000        // VarDcl: the matched place's copy or move, made by the arm that binds it
// The hidden variable holding a '?' operand (parsePropagate). Many hidden variables
// are named '_', so the name alone does not say this one belongs to a '?'. 0x0040
// because it is a type flag on a type, and a variable is not one.
#define FlagQuesHeld  0x0040        // VarDcl: holds the operand of a '?'

// Flags used across all types
#define MoveType           0x0001  // Type's values impose move semantics (vs. copy)
// 0x0002 was ThreadBound, set as a type was laid out. Whether a type's values
// may cross threads is now asked of the whole type when something crosses
// (itypeThreadBound), which follows references to types not yet laid out.
#define OpaqueType         0x0004  // Type cannot be instantiated as a value (opaque struct, fn, abstract trait)
#define ZeroSizeType       0x0008  // Type has no size in memory (void, empty struct)

// OpaqueType says a value of this type may not be held, and three unrelated
// facts set it: the type was declared @opaque, it is a trait or an '@unsized'
// enum, or a field of it is unsized. Only the first means there is no
// layout to generate -- a trait's own fields are known and are a prefix of every
// implementer's, and a struct with an unsized field is refused by type check
// (ErrorNoSize) long before generation. So generation asks this, not OpaqueType.
#define DeclaredOpaque     0x0100  // Type was declared @opaque: it has no fields

#define TraitType          0x0010  // Is a trait (vs. struct)
#define SameSize           0x0020  // Every variant is padded out to the size of the largest
#define HasTagField        0x0040  // A trait/struct has an enumerated field identifying the variant type
#define NullablePtr        0x0080  // trait/struct has nullable pointer, generating optimized data

// An 'enum': the closed family. Its variants are declared inside it, the
// compiler owns its layout -- the tag at position 0, the common fields spliced
// into every variant, and the padding SameSize asks for -- and its variant set
// is its identity. 'trait' is the open abstraction and carries none of that.
// Read wherever a diagnostic must name the construct the author wrote, and to
// decide what a body may declare. Carried by the enum, not by its variants.
//
// 0x0800 rather than a lower bit: 0x0200 and 0x0400 are spoken for across every
// block, and 0x1000 upward are the progress marks a type carries.
#define EnumType           0x0800  // Is an enum: a closed set of variants

// Type check progress, carried by every declaration. These are type check's
// marks and no other phase's: inodeTypeCheck sets and tests them, and neither
// name resolution nor flow analysis reads or writes them.
//
// TypeChecking means a declaration's type check has begun: it can still answer
// what it has already established, which for a type is its identity but not yet
// its size. TypeChecked means its type check finished -- for a nominal type that
// is *laid out*, set before its methods are checked so that a method may use its
// own type by value. See compiler/c/doc/phases/type-check.md.
#define TypeChecked        0x8000  // Type check of this declaration finished
#define TypeChecking       0x4000  // This declaration's type check has begun

// Name resolution progress, carried by a module and by a struct or trait only:
// the two declarations name resolution reaches by demand rather than in walk
// order. A type's members must be complete -- its own fields and its base's
// defaults in place -- before a type that is-a or mixes it in reads them, so that type
// is resolved when it is first needed, and a module ahead of the modules that
// import it. Set and tested by modNameRes and structNameRes, and read nowhere
// else. 0x1000 and 0x2000 are free of every block above.
#define NameResolved       0x2000  // Name resolution of this module or type finished
#define NameResolving      0x1000  // Name resolution of this module or type has begun

// Allocate and initialize the INode portion of a new node
#define newNode(node, nodestruct, nodetype) {\
    node = (nodestruct*) memAllocBlk(sizeof(nodestruct)); \
    node->tag = nodetype; \
    node->flags = 0; \
    node->instnode = NULL; \
    node->lexer = lex; \
    node->srcp = lex->tokp; \
    node->linep = lex->linep; \
    node->linenbr = lex->linenbr; \
}

// Copy lexer info over to another node
#define copyNodeLex(newnode, oldnode) { \
    (newnode)->lexer = (oldnode)->lexer; \
    (newnode)->srcp = (oldnode)->srcp; \
    (newnode)->linep = (oldnode)->linep; \
    (newnode)->linenbr = (oldnode)->linenbr; \
}

// Copy lexer info over
void inodeLexCopy(INode *new, INode *old);

// Helper functions for serializing a node
void inodePrint(char *dir, char *srcfn, INode *pgm);
void inodePrintNode(INode *node);
void inodeFprint(char *str, ...);
void inodePrintNL();
void inodePrintIndent();
void inodePrintIncr();
void inodePrintDecr();

// Is this node an expression, a type, or a meta node? The isExpNode,
// isTypeNode and isMetaNode macros above are the way to ask.
int inodeIsExp(INode *node);
int inodeIsType(INode *node);
int inodeIsMeta(INode *node);

// Could this node, in a generic's template, be a type once the generic's
// parameters are substituted, though it is not one yet?
int inodeIsProvisionalType(INode *node);

// Does this node declare a named item, and is it a type that supports methods?
// The isNamedNode and isMethodType macros above are the way to ask.
int inodeIsNamed(INode *node);
int inodeIsMethodType(INode *node);

// Obtain name from a named node
Name *inodeGetName(INode *node);

// Obtain the declaration facts of a node that declares a symbol, or NULL if it does not
DclInfo *inodeGetDclInfo(INode *node);

// Obtain the module or type node a declaration lives in, or NULL if it has none
INode *inodeGetOwner(INode *node);

// Is this a declaration that carries its own analysis marks?
int inodeIsDcl(INode *node);

// Determine whether a named node is private: its DclPrivate bit when it carries
// DclInfo, else its spelling
int inodeIsPrivate(INode *node);

// Determine whether a declaration is a member reached through a receiver
int inodeIsMember(INode *node);

// Determine whether an earlier diagnostic already marked this node as bad
int inodeIsError(INode *node);

// Verify IR well-formedness across the whole program (--checktree)
void inodeCheckTree(INode *pgm);

// List the program's unconstrained operations (--report-trust, ir/trustreport.c)
void trustReport(INode *pgm);

// 'trust' is lexical: the parser records the text each one covers, from the
// keyword to the last token's end, and trustCovers asks whether a node's text
// is inside one (ir/trustreport.c)
void trustAddRange(char *start, char *end);
int trustCovers(INode *node);

// Dispatch a node walk for the name resolution pass
// - pstate is helpful state info for node traversal
// - node is a pointer to pointer so that a node can be replaced
void inodeNameRes(NameResState *pstate, INode **pgm);

// Dispatch a node walk for the current semantic analysis pass
// - pstate is helpful state info for node traversal
// - node is a pointer to pointer so that a node can be replaced
// - expectType is the type expected of an expression node (or unknownType)
// See conec.c for high-level info about the type checking pass
void inodeTypeCheck(TypeCheckState *pstate, INode **pgm, INode *expectType);

// An expression already checked, that a node built round it now holds ('Some(value)' for a value
// converted to an Option): the walk does not check it again. NULL when none
extern INode *inodeCheckedOnce;

// The state of the innermost inodeTypeCheck still running, or NULL when no type
// check is: what a type comparison reads to know which code is asking
extern TypeCheckState *inodeCheckState;

// Perform a node walk for the current semantic analysis pass (w/ no type expected)
// - pstate is helpful state info for node traversal
// - node is a pointer to pointer so that a node can be replaced
void inodeTypeCheckAny(TypeCheckState *pstate, INode **pgm);

#endif
