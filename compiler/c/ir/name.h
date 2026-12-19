/** Name handling - general purpose
 *
 * @file
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef name_h
#define name_h

#include <stdlib.h>

// Name is an interned symbol, unique by its collection of characters (<=255)
// A name can be hashed into the global name table or a particular node's namespace.
// The struct for a name is an unmovable allocated block in memory
typedef struct Name {
    INode *node;             // Node currently assigned to name
    size_t hash;             // Name's computed hash
    unsigned char namesz;    // Number of characters in the name (<=255)
    char namestr;            // First byte of name's string (the rest follows)
} Name;

// Common symbols - see nametbl.c
extern Name *anonName;  // "_" - the absence of a name

// Is this the name of a hidden variable a match or a bound 'if' keeps its matched value
// in? '_' is the one of a match or an 'if' statement, each a block of its own. A
// let-else, 'let Ok(n) = r else {...};', stands in the block with other statements,
// which may be another let-else, so each of its hidden variables is named for itself,
// "-held1" for a value it holds and "-arm2" for the place its binding takes from.
int nameIsMatchHolder(Name *name);
extern Name *tempName;    // "-_"
// "-temp": the hidden local of a block that a temporary its borrow extends
// becomes ('let r = &make();', varDclExtend). No source can spell it.
extern Name *tempLocalName;
// "-bound": the hidden local a pattern binding to a type-variant's contents
// reads them from: the matched value under the variant's name, declared just
// before the binding (castBindProject). No source can spell it.
extern Name *matchAliasName;
// "(payload)": the one field of a type-variant ('Ok(i32);'), which holds the
// contents and has no name a program can write.
extern Name *payloadName;
extern Name *selfName;  // "self"
extern Name *staticLifeName;  // "'static", the global lifetime (lifetime.h)
extern Name *unknownBrandName; // "'=?", an invariant lifetime nothing is known of: the same as none
extern Name *selfTypeName; // "Self"
extern Name *thisName;  // "this"
extern Name *dropName;  // "drop": the finalizer the compiler gives a module
// "-drop": the drop the compiler gives a type (structSetDropFn,
// structSetEnumDropFn). 'drop' is an ordinary method name, so the generated one
// takes a name no plainly written method has, and the two never share a symbol.
extern Name *typeDropName;
// "-eq": the comparison the compiler gives an enum whose variants carry fields
// (structSetEnumEqFn). No source can spell it, so it collides with no name.
extern Name *enumEqName;
extern Name *cloneName; // "clone" method
extern Name *finalName; // "final": a type's finalizer method, and a module's own finalizer
// "-final": an enum's 'final' as cloned into a variant that declares its own,
// which the variant's drop calls right after that one. No source can spell it,
// so it collides with no method a variant declares and no name reaches it.
extern Name *enumFinalName;
extern Name *initName;  // "init": a module's initializer
extern Name *lazyName;   // "lazy": before a macro parameter's type, it marks the parameter substituted whole (a contextual word)
extern Name *typeWordName; // "type": in a trait's body, before a name, it declares an associated type (a contextual word)
extern Name *yieldsName; // "yields": after a function's parameters, it makes the function a generator (a contextual word)
extern Name *endsName;   // "ends": after a generator's yielded type, the type of the value it ends with (a contextual word)
extern Name *nextName;  // "next": the method a cursor, and a generator, is walked by

// "tag" -- the discriminant's type. Recognized where a field's type is written
// and nowhere else, so 'pub tag: i32' still declares a field named 'tag'. An
// enum places its own discriminant explicitly, for alignment, by writing
// '_: tag' for it.
extern Name *tagName;

extern Name *plusEqName;   // "+="
extern Name *minusEqName;  // "-="
extern Name *multEqName;   // "*="
extern Name *divEqName;    // "/="
extern Name *remEqName;    // "%="
extern Name *orEqName;     // "|="
extern Name *andEqName;    // "&="
extern Name *xorEqName;    // "^="
extern Name *shlEqName;    // "<<="
extern Name *shrEqName;    // ">>="
extern Name *lessDashName; // "<-"

extern Name *plusName;     // "+"
extern Name *minusName;    // "-"
extern Name *istrueName;   // "isTrue"
extern Name *multName;     // "*"
extern Name *divName;      // "/"
extern Name *remName;      // "%"
extern Name *orName;       // "|"
extern Name *andName;      // "&"
extern Name *logicOrName;  // "||"
extern Name *logicAndName; // "&&"
extern Name *xorName;      // "^"
extern Name *shlName;      // "<<"
extern Name *shrName;      // ">>"

extern Name *incrName;     // "++"
extern Name *decrName;     // "--"
extern Name *incrPostName; // "+++"
extern Name *decrPostName; // "---"

extern Name *eqName;       // "=="
extern Name *neName;       // "!="
extern Name *sameName;     // "===", identity: do two references point to the same place?
extern Name *notSameName;  // "!=="
extern Name *leName;       // "<="
extern Name *ltName;       // "<"
extern Name *geName;       // ">="
extern Name *gtName;       // ">"
extern Name *threeWayName; // "<=>", three-way comparison

extern Name *parensName;   // "()"
extern Name *indexName;    // "[]"
extern Name *refIndexName; // "&[]"

extern Name *optionName;   // "Option"

extern Name *parseName;    // "parse", a number type's reading of text: 'i32.parse(s)'
extern Name *tryFromName;  // "tryFrom", a number type's checked conversion: 'u8.tryFrom(x)'
extern Name *fromName;    // "from", a number type's conversion: 'u64.from(count)'
extern Name *selectName;   // "select", a mask's choice between two vectors: 'm.select(a, b)'
extern Name *joinName;     // "join", two vectors laid end to end: 'a.join(b)'
extern Name *hashName;     // "hash", what core's Hash trait requires: 'key.hash(h)'
extern Name *hashTraitName;  // "Hash", core's trait of a value that feeds a hasher
extern Name *cloneTraitName; // "Clone", core's trait of a value that can be duplicated on request
extern Name *serializeTraitName;   // "Serialize", core's trait of a type that writes itself through a Serializer
extern Name *deserializeTraitName; // "Deserialize", its reading twin
extern Name *defaultTraitName; // "Default", core's trait of a type made by `T()`, with no arguments
extern Name *eqTraitName;   // "Eq", core's trait of a value that has '=='
extern Name *iteratorTraitName; // "Iterator", core's trait of a cursor, whose shared methods come with its declaration
extern Name *hasherName;     // "Hasher", core's hasher, the algorithm a Hash feeds
extern Name *writeU64Name;   // "writeU64", the Hasher method an integer's hash feeds its bits through

// The contextual words of a '<-' list's entries, 'n of x' and 'fill x': names
// everywhere else, read as words only on the right of '<-' (parseEntry); and
// the two methods 'fill' asks a collection, how many values it holds and how
// many it has room for (contents.c)
extern Name *ofName;       // "of"
extern Name *fillName;     // "fill"
extern Name *lenName;      // "len"
extern Name *capacityName; // "capacity"

// The two methods 'each' asks of its source (each.c): 'next', which makes the
// source a cursor to walk as it is, and 'iter', which gives one; and the two
// variants of the Option 'next' answers, matched by name
extern Name *nextName;     // "next"
extern Name *iterName;     // "iter"
// 'parallel', a word only directly before 'each'; and 'split', the method that,
// with 'len', makes a source a ParallelIterable (pareach.c)
extern Name *parallelName; // "parallel"
extern Name *splitName;    // "split"
extern Name *someName;     // "Some"
extern Name *noneName;     // "None"
// What '?' asks of the value it is given and of the function it is in
// (propagate.c): core's Result and its two variants, matched by name; and the
// method a 'main' that returns a Result prints its error with
extern Name *resultName;   // "Result"
extern Name *okName;       // "Ok"
extern Name *errorVariantName; // "Err", Result's failure
extern Name *reportName;   // "report"

// The methods a region's annotation struct may declare, which the compiler
// calls at each reference event (ir/types/region.c), and the built-in trait
// that checks them
extern Name *allocMethodName;  // "alloc"
extern Name *allocImmMethodName; // "allocImm", the method of a region value that 'new a[imm, T](...)' calls
extern Name *allocRegionMethodName; // "allocRegion" [provisional], the method of a value that leads to a region: 'new x[T](...)' allocates in the region it gives
extern Name *initMethodName;   // "init"
extern Name *aliasRefMethodName;  // "aliasRef"
extern Name *aliasCheckMethodName; // "aliasCheck"
extern Name *dealiasRefMethodName; // "dealiasRef"
extern Name *freeMethodName;   // "free"
extern Name *markMethodName;   // "mark", which a traced region's trace calls
extern Name *writeBarrierMethodName; // "writeBarrier", called after a traced reference is stored where no root is
extern Name *regionRefName;    // "RegionRef"
extern Name *tracedTraitName;  // "Traced", a region ref whose references are traced
extern Name *threadSafeTraitName; // "ThreadSafe", a region ref whose owners several threads may hold
extern Name *actorLocalTraitName; // "ActorLocal" [provisional], a traced region ref collected only between one actor's messages

// The built-in marker traits every type has exactly one of (corelib.c)
extern Name *moveTraitName;    // "Move"
extern Name *copyTraitName;    // "Copy"
extern Name *shapeChangingTraitName; // "ShapeChanging", a container that may move its elements
extern Name *noLoanMutTraitName;     // "NoLoanMut", a container whose mutable element borrows loan nothing
extern Name *noLoanReadTraitName;    // "NoLoanRead", a container whose read-only element borrows loan nothing
extern Name *carriesRegionTraitName; // "CarriesRegion", a type whose memory comes from a region it is handed and keeps
extern Name *erasedName;         // "Erased", core's value known only by its type record: what an arena's gcTraceElements gives references to
extern Name *gcTraceElementsTraitName;  // "GcTraceElements", a type saying how a collector reaches what it holds in memory it points to
extern Name *gcTraceElementsMethodName; // "gcTraceElements", the method such a type declares: a cursor over writable references to its elements
extern Name *visitMethodName;    // "visit", which a counted region's trace calls to trace an object once per collection
extern Name *soaLayoutTraitName;    // "SoaLayout", a type holding its rows as columns, one per field of the row type
extern Name *atomicValueTraitName;   // "AtomicValue", a value changed only by atomic operations
extern Name *integerTraitName;   // "Integer", the integer types, which a constraint may ask for
extern Name *floatTraitName;     // "Float", f32 and f64
extern Name *signedTraitName;    // "Signed", the signed integers and the floats
extern Name *unsignedTraitName;  // "Unsigned", the unsigned integers
extern Name *numericTraitName;   // "Numeric", every number type: the integers and the floats
extern Name *pointerTraitName;   // "Pointer", the raw pointer types, which a constraint may ask for
extern Name *sendableTraitName;  // "Sendable", a type whose values may cross to another thread, which a constraint may ask for
extern Name *shareableTraitName; // "Shareable", a type a borrow of which may be held by several threads at once, which a constraint may ask for
extern Name *shapeKeepingTraitName; // "ShapeKeeping", the marker after a '+' on a virtual reference: calls through it reshape nothing the caller holds a borrow into
extern Name *sizedTraitName;     // "Sized", a type whose size is known at compile time, which a constraint may ask for
extern Name *dynSizedTraitName;  // "DynSized", a type whose size is known at compile time or carried by a reference to it
extern Name *immutableTraitName; // "Immutable", a marker a type declares: its references default to imm, and mut is refused on it
extern Name *strTypeName;       // "str", the dynamically sized body of bytes
extern Name *cstrTypeName;      // "cstr", a borrowed C string: one pointer to bytes that end in a NUL
extern Name *cstrPtrFieldName;  // "p", the pointer inside it

// The built-in trait a lock permission declares, and the methods the compiler
// calls on it as a borrow through a lock-managed reference begins and ends
// (ir/types/permission.c)
extern Name *lockPermTraitName;     // "LockPermission"
extern Name *acquireMutMethodName;  // "acquireMut", taken for a mutable borrow
extern Name *releaseMutMethodName;  // "releaseMut"
extern Name *acquireReadMethodName; // "acquireRead", taken for a read-only borrow, where declared
extern Name *releaseReadMethodName; // "releaseRead"

typedef struct VarDclNode VarDclNode;

// Spell the linker symbol of a declaring node (fn or global variable) into buf,
// which is returned: '_C' and the declaration's path, or the declared name
// alone for a C-style name and for a root declaration that is not an instance
// of a generic. Empty for an unnamed fn.
char *nameSymbol(char *buf, INode *dclnode);

// Spell a type into the buffer, returning the position after it. Where an
// instance of a generic carries its type arguments.
char *nameType(char *bufp, INode *vtype);

// Spell the name of a trait's vtable into buf, which is returned: '<Trait>:Vtable'.
// An LLVM type name, not a symbol.
char *nameVtable(char *buf, INode *trait);

// Spell the symbol of the vtable an implementing type supplies for a trait
// into buf, which is returned: '_CY<type><trait-path>'
char *nameVtableImpl(char *buf, INode *impl, INode *trait);

// Spell the symbol of a trait's vtable list into buf, which is returned: '_CL<trait-path>'
char *nameVtableList(char *buf, INode *trait);

// Spell the symbol of a callable trait's stub for plain functions (or, with
// 'vtable', of the vtable holding it) into buf, which is returned
char *nameVtableStub(char *buf, INode *trait, int vtable);

// Spell the symbol of the thunk filling one vtable slot into buf, which is
// returned: '_CY<type><trait-path><slot-ident>'
char *nameVtableThunk(char *buf, INode *impl, INode *trait, Name *slot);


#endif
