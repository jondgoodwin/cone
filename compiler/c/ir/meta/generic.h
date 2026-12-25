/** Handling for generic nodes (also used for macros)
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef generic_h
#define generic_h

typedef struct GenericInfo {
    Nodes *parms;            // Declared parameter nodes w/ defaults (GenVarTag)
    Nodes *memonodes;        // Pairs of memoized generic calls and cloned bodies
    Nodes *where;            // A generic type's constraints: conditions, all required (below)
} GenericInfo;

// Create a new generic info block
GenericInfo *newGenericInfo();

// Name resolution of a generic function's or type's type parameters, inside
// the hooked context its caller pushed: all are hooked first, then what follows
// each is resolved, so a bound may name a parameter declared after it
void genericParmsNameRes(NameResState *pstate, Nodes *parms);

// Serialize
void genericInfoPrint(GenericInfo *info);

// Value parameters, '[N usize]': a number the instance is made for, used only as
// itself -- an array's size, 'Array[T, N]', or a value in the body. The
// parameter is a GenVarDclNode whose 'valtype' is its integer type; its argument
// is a ULit of that type, written ('dot[3]') or read off an argument's array
// size when inferred ('&Array[f32, N]' given '&Array[f32, 3]').
//
// The value parameter a node is a use of, or NULL
GenVarDclNode *genericValueParmOf(INode *node);
// Does this size, as written, mention a value parameter? A size that is exactly
// one is the parameter's own use, which is fine; arithmetic over one is not
// supported (ErrorGenValueArith), checked where the array type is lowered
int genericMentionsValueParm(INode *node);

// The signature of a function type or a function reference type, else NULL
struct FnSigNode *genericFnTypeSig(INode *type);
// The method of an argument type that meets a trait's method, or NULL (row 1409, lifeInstanceLend)
struct FnDclNode *genericTraitMethodOf(INode *argtype, struct FnDclNode *traitmeth);
struct FnDclNode *genericArityMethodOf(INode *binding, uint32_t wanted);
// Does this generic take a value parameter?
int genericHasValueParm(GenericInfo *info);
// A generic type alias is refused a value parameter (ErrorGenValueParm), after
// its parameters' annotations are resolved; 'aliasname' is its name
void genericRefuseValueParms(Nodes *parms, Name *aliasname);
// Note a generic function's name, for fnCallMethodTypeArgs, when it takes a
// value parameter; and ask whether a name was noted
void genericValueFnNote(Nodes *parms, Name *name);
int genericValueFnNamed(Name *name);

// Obtain the GenericInfo a declaration carries, or NULL if it is not a generic.
// This is what distinguishes a generic from every other declaration: a generic
// is an ordinary FnDcl, StructNode or ModuleNode with a parameter list
// attached, and not a declaration node of its own.
GenericInfo *genericGetInfo(INode *node);

// Bound the nesting of generic instantiation and macro expansion.
//
// Both work by cloning a declaration and analyzing the clone, and analyzing it
// can expand the same declaration again at larger arguments. Every expansion is
// a distinct node, so the TypeChecking mark never sees such a cycle -- nothing ever
// returns to the same node. Depth is the only thing that tells a generic that
// terminates from one that does not, and past the limit it is the C stack the
// walk runs on that gives out, with no diagnostic at all.
//
// Enter reports and returns 0 when the limit is reached; the caller substitutes
// an error node for what it could not expand. From then until the outermost
// expansion has unwound, Enter returns 0 without a report: what the levels
// above try next is not started, so an expansion that branches still ends.
// Every successful Enter is paired with an Exit once the expansion has been
// analyzed.
int genericInstantiateEnter(INode *errnode);
void genericInstantiateExit();

// The expansion depth, kept with a layout a reference's target left waiting and
// restored while it is laid out: an instance laid out later is still that deep,
// so an expansion through references ('next &Box[Box[T]]') is bounded too
uint32_t genericInstantiateDepth();
void genericInstantiateDepthSet(uint32_t depth);

// A typed 'let' or an assignment's target states the type its value is wanted
// as: 'genericStatedType' is it while the value is checked, and fnCallTypeCheck
// sets 'genericExpectStated' for the call whose expected type it is, and only it.
extern int genericExpectStated;
extern INode *genericStatedType;

// Perform generic substitution, if this is a correctly set up generic "fncall".
// A type parameter the arguments leave unsaid is read off 'expectType', the type
// the call's value is wanted as (unknownType if nothing says): see
// genericInferFromExpected in generic.c.
// Return 1 if done/error needed. Return 0 if not generic or it leaves behind a lit/fncall that needs processing.
int genericSubstitute(TypeCheckState *pstate, FnCallNode **nodep, INode *expectType);

// Replace a use of a generic alias, 'Items[i32]', by its target with the
// arguments substituted, after counting them and checking its bounds. Returns 1
// if the node was such a use (replaced, or an error), else 0.
int genericAliasExpand(TypeCheckState *pstate, FnCallNode **nodep);

// A macro's type parameters, inferred from its arguments by the rules a
// generic function's are from a call's. 'parmtypes' and 'args' are paired, a
// parameter's type as written and its argument type checked, a pair left out
// where either is NULL. The type arguments, one nothing said left NULL, or
// NULL once two arguments are reported to disagree. 'prior', or NULL, is what
// earlier arguments said, which these must agree with.
Nodes *genericInferMacroParms(TypeCheckState *pstate, Nodes *typeparms, Nodes *parmtypes, Nodes *args,
    Nodes *prior, INode *errnode, Name *name);
// Report the type parameters genericInferMacroParms left NULL in 'typeargs'
void genericMacroMissingParms(Nodes *typeargs, Nodes *typeparms, Name *name, INode *errnode);

// A generic's instance made inside a trial (error.h) for a type the trial made
// (a closure's hidden struct) is the trial's: it is memoized while the trial
// runs, so the trial's own check can find it again, and taken out once the
// outermost trial has closed, so it is never generated. Called after a trial
// closes; does its work only when none is open.
void genericTrialPurge(void);

// The instance of generic method 'genmeth' that a call on a receiver names,
// its type arguments 'typeargs' or, when NULL, inferred from the call's
// arguments and from 'expectType', the type its value is wanted as. NULL once
// an error is reported.
FnDclNode *genericMethodInstance(TypeCheckState *pstate, FnCallNode *callnode, FnDclNode *genmeth, Nodes *typeargs,
        INode *expectType);

// 'Bag.make(x)', a static function of a generic type named through the type
// itself, infers the type's parameters with the function's own, by the rules a
// generic function's call uses. This is the function as such a generic: its
// type's parameters and then its own, over the same signature, for the
// arguments to be checked against.
FnDclNode *genericOwnerProxy(FnDclNode *method);

// The instance of the generic type that the call 'node' names through one of
// 'candidates', its static functions of the name written, as a name use of the
// instance. The arguments are already checked. 'inferred' gets the candidates
// that infer it, which alone compete for the call. NULL once an error is
// reported: a parameter that nothing says, or candidates that infer different
// instances.
INode *genericInferOwner(TypeCheckState *pstate, FnCallNode *node, Nodes *candidates, INode *expectType,
        Nodes **inferred);

// Is 'fn' one of the instances made of generic function or method 'generic'?
int genericIsInstanceOf(INode *fn, FnDclNode *generic);

// Can a call passing 'self' (NULL if none) and 'args' call generic 'generic', a
// candidate of an overload set, whose every type parameter is bound to a
// function signature? 'args' fill the signature's parameters from 'firstparm'
// on when there is no 'self' (1 for a method's call whose receiver is not among
// them); a closure literal among them, not yet checked, is taken to fit its
// parameter. Nothing is inserted into the call.
int genericOverloadViable(FnDclNode *generic, INode **self, Nodes *args, uint32_t firstparm);

// The signature a closure literal given as argument 'argi' of a call of this
// generic function or method is to fit (closure.h); see generic.c
FnSigNode *genericParmBound(FnDclNode *generic, uint32_t pos, INode **refperm);

// The plain trait that bounds the type parameter parameter 'pos' is (or is a
// reference to), where a closure literal given there fills the trait's one method
StructNode *genericParmTraitBound(FnDclNode *generic, uint32_t pos, INode **refperm);

// Refuse, at the caller's argument, a callable whose '()' changes its state given
// to a generic parameter taken as '&F'. 0 once reported.
int genericCallablePermCheck(FnDclNode *generic, Nodes *valueargs, uint32_t firstparm);

// Append a checked signature as a message spells it: 'fn(&Person, &Person) i32'
void genericFnSigCat(char *buf, size_t size, FnSigNode *sig);
FnSigNode *genericClosureSig(TypeCheckState *pstate, FnDclNode *generic, Nodes *args, uint32_t firstparm,
        uint32_t argi, INode **refperm);

// What an argument of a generic call is wanted as, read off the parameter it fills
// with the type parameters the other (checked) arguments and the type expected of
// the call's value say; NULL where some are still unsaid. See generic.c.
INode *genericFnArgExpect(TypeCheckState *pstate, FnDclNode *generic, Nodes *args, uint32_t argi,
        uint32_t firstparm, INode *expectType, uint32_t variants);
INode *genericStructArgExpect(TypeCheckState *pstate, StructNode *generic, Nodes *args, uint32_t argi,
        INode *expectType, uint32_t variants);
// ('variants': bit j set when argument j is a variant of a non-generic enum, which
// says nothing of the bare type parameter it fills.)

// Does a generic variant have a type parameter none of its fields names ('None')?
int genericVariantParmUnnamed(StructNode *variant);

// Constraints:'where T is Name && ... || ...', and the inline '[T Name + Name]'.
//
// A 'where' list holds conditions, every one of which must hold: the operands
// of the '&&'s at the top of what was written, each in its own element. A
// condition is a clause, 'T is Name' -- an IsTag CastNode whose 'exp' is a use
// of the type parameter it constrains and whose 'typ' is a use of the trait --
// or an OrLogicTag or AndLogicTag LogicNode joining two conditions. A generic
// type's own list is its GenericInfo's; a function's -- a generic function's
// requirements, a generic type's method's conditions -- is its FnDcl's. Each
// condition is checked by evaluating it once the parameters' arguments are
// known, never solved and never used to infer.

// Resolve a declaration's constraints, once its type parameters are hooked:
// fold what each parameter's annotation names into 'where' as clauses of its
// own, and resolve and vet every clause, dropping any condition with a clause
// whose subject is not a type parameter of this generic, or of the type it is
// a member of, or whose name is not a trait
void genericConstraintsNameRes(NameResState *pstate, Nodes *parms, Nodes **wherep);

// Associated types: 'type Cursor: Iterator[T];' in a trait is a parameter of the
// trait that no use writes (FlagAssocType), after the written ones. A use names
// the trait with the written arguments alone, 'C: Iterable[T]'; the type meeting
// it says the rest, by an alias it declares, 'alias Cursor = ListIter[T];', or by
// the shape of its methods, the one mentioning it ('iter''s return type). Generic
// code names it through the parameter, 'C.Cursor', resolved in each instance.

// How many of a generic's parameters a use writes: all but its associated types
uint32_t genericWrittenCount(GenericInfo *info);

// Does this generic (a trait) declare an associated type?
int genericHasAssoc(GenericInfo *info);

// A trait whose every parameter is an associated type is written bare, 'C:
// Holder', in a bound or an 'is' list: the name, resolved, is replaced by its use
// with no written arguments, 'Holder[]', completed as any other use is
void genericAssocBareUse(INode **nodep);

// 'C.Cursor' in a generic's template, C a type parameter whose bound declares
// Cursor: rewritten as the path the instance resolves, 'Iterable[T].Cursor(C)',
// and 1 returned. 'C.Nope', where C's bounds declare associated types but none
// of that name, is refused (1, reported). 0 for any other path.
int genericAssocPathNameRes(NameResState *pstate, FnCallNode **nodep);

// Is this the path genericAssocPathNameRes made? Then it stands for a type once
// its parameter is substituted
int genericAssocPathIs(INode *node);

// Is it such a path in an instance, its parameter substituted by a type? Then it
// is a type, which type check replaces with the one it names
int genericAssocPathIsType(INode *node);

// 'Iterable[i64].Cursor(Bag)' in an instance: the type Bag says its Cursor is,
// which replaces the node. 0 for any other call.
int genericAssocPathTypeCheck(TypeCheckState *pstate, INode **nodep);

// An entry of a type's 'is' list naming a trait with associated types,
// 'is Iterable[i64]': completed with what 'type' says they are, so that it names
// the trait's instance. 0, reported, where the type does not say them.
int genericAssocCompleteIs(TypeCheckState *pstate, INode *entry, StructNode *type);

// Resolve and vet the condition on one entry of a generic type's 'is' list,
// 'is Move if T is Move', once its type parameters 'parms' are hooked: a
// condition as a 'where' clause writes one, each clause asking about one of
// 'parms'. Returns 0, reported, where any clause is refused. An instance has
// the entry where its arguments make the condition true (genericInstantiate
// evaluates it, as it does a method's 'where').
int genericIsConditionNameRes(NameResState *pstate, Nodes *parms, INode *cond);

// A type-fact '#if' asks what a type parameter is, as a 'where' clause does, and
// may negate it. Its condition is resolved here (0, reported, where a clause is
// refused) and decided once a clone has substituted the instance's arguments:
// 1, 0, or -1 while it still turns on a parameter bound elsewhere.
int genericHashCondNameRes(NameResState *pstate, INode *cond);
int genericHashCondHolds(INode *cond);

// Is 'type' what 'trait' says, as a constraint asks it? A marker trait -- one
// requiring nothing of a value, the compiler's own among them -- by the
// compiler's grant or an 'is' declaration only; any other trait by a
// declaration or by fitting it structurally
int genericTypeIs(INode *type, StructNode *trait);

// Does the generic 'inst' is an instance of declare, by an 'is' entry, that it is 'trait' of itself
// ('List[T] is Deserialize[List[T]] if T is Deserialize[T]'), its condition holding at the instance's
// arguments? Answered from the declaration, so it holds before the instance is type checked. Only the
// generic trait 'trait' is an instance of is used, not its argument.
int genericDeclaresSelfByEntry(StructNode *inst, StructNode *trait);

// Judge again each instance whose 'T is Sendable' was met while a struct its
// argument reaches was not yet laid out, and refuse one that is not after all.
// Called once, when type check has finished.
void genericSendableCheckAll();

// Why a type is not Sendable, as the thread check's diagnostics say it: where
// the culprit sits in it, into 'what', and what kind of thing it is, into
// 'reason', each 512 bytes. Returns whether the cause is a borrow or a
// permission, which a diagnostic says is not a local's own 'var'. 'how' is how
// the check was made: whether a borrow of the whole program may cross there
int genericNotSendableWhy(INode *arg, char *what, char *reason, StaticBorrow how);
// Is a type, or what it points at, an instance made with a number?
int genericHasNumberArg(INode *type);

// A type named with its arguments ('Wrap[Option[i64]]') in a fresh buffer
void genericTypeSpell(char *buf, size_t size, INode *type);

// Why a type is not Shareable: what the reference found first (itypeNotShareableWhy)
// is and why it may not be held by several threads at once, into 'reason'
void genericNotShareableReason(INode *culprit, int fix, char *reason, size_t size);

// "it borrows 'hf' (Rc[imm, Grid])": the captured variable that keeps a closure
// from being Shareable, and where its type holds the culprit without being it,
// what that is
void genericCapSentence(struct ClosureCap *cap, INode *culprit, char *buf, size_t size);

// The captured variable of the closure whose hidden struct is 'type' whose type
// makes it not Shareable (a variable it borrows, or a state entry it holds), or
// NULL where 'type' is no closure's, or each is Shareable. 'mutrule' as
// itypeNotShareableWhy's.
struct ClosureCap *genericClosureNotShareableCap(INode *type, int mutrule);

// When the method or function 'name' is absent from the generic type instance
// 'typedcl' because its 'where' clause is not met there, report so at
// 'errnode', naming the clause, and return 1. Otherwise return 0.
int genericReportAbsent(INode *errnode, INode *typedcl, Name *name);

// The generic type (or generic variant) whose instance 'inst' is, or NULL
// where 'inst' is no generic type's instance
StructNode *genericTypeTemplate(StructNode *inst);

// Decide now the members of instance 'instance' whose 'where' waited on an
// argument's layout (StructNode.latewhere), where every argument can be laid
// out: called wherever the instance's members are read, so that a member its
// arguments leave out is neither selected nor checked, whatever is in flight.
void genericLateWhereNow(StructNode *instance);

// Is 'member' of struct 'type' reached by code in a generic's instance THROUGH
// the generic's bound? True when 'node' (any node of the instance: a call, a
// function) was instantiated from a generic one of whose type parameters is
// bounded by a trait, 'type' is that parameter's argument and declares the
// trait with 'is', and the trait requires a member by this name. Such a type has
// asserted the fit itself and meets the trait everywhere, so a private member
// is named by the body as the bound promised (struct.md, "A private member of a
// type meets a trait's requirement only for code inside the module declaring
// the type").
int genericBoundReachesMember(INode *node, StructNode *type, Name *member);

// Is this function a member of a generic type's template that exists only
// where its clause holds? A use of one from an instance is a use of what that
// instance does not have; report it at 'errnode' and return 1.
int genericReportTemplateMember(INode *errnode, FnDclNode *fn);

#endif
