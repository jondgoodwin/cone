/** Handling for field declaration nodes
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#ifndef fielddcl_h
#define fielddcl_h

// A fold clause -- 'use a, b as c' or 'use * but d' -- saying which names of a
// source type become names of the type it is written in, under what spelling.
//
// It is written at three sites, and the source differs. On a FIELD the source
// is the field's type, and the clause follows the type: 'engine Engine use *'.
// On a module's GLOBAL it is the same shape and the same source rule, and what
// it folds into is the module: 'config Config use *'. In a TYPE BODY the clause
// is the whole statement and names its source itself, a SIBLING enrichment of
// the same base: 'use Trig but atan'. There the whole member set is the default,
// because that is what naming a sibling asks for, so a clause with no list is a
// star clause.
//
// Expanded by structFoldExpand for a field, foldGlobalExpand for a global and
// structUseSiblingExpand for a sibling, each of which is what binds an item's
// target.
typedef struct FoldClause {
    INode *at;          // A node positioned at the clause's 'use': where its diagnostics land, and where a star-made alias is placed
    Nodes *items;       // An AliasDclNode per admitted name: the local spelling, targeting the spelling in the source type
    Nodes *excludes;    // A member name use per name after 'but' (NULL when none)
    uint16_t star;      // Every public member not excluded; the items are made at expansion
    uint16_t expanded;  // Expansion has run on this node (a clone starts over)
    uint16_t ispub;     // 'pub use': the bindings it makes are visible outside the namespace folding them
} FoldClause;

// Field declaration node. Two of its slots serve name folding, and each is
// empty when it does not apply: a declared field may carry a fold clause; a
// folded copy carries a hop. A folded copy is a copy of the field it stands
// for -- its own type, permission and index within its own type -- reached
// through the field of this type that 'hop' names, which is a declared field
// or another copy, so the chain always ends at a declared field. A copy lives
// in the type's namespace only, never in its field list.
typedef struct FieldDclNode {
    DclScopeHdr;               // 'vtype': field's type; namesym; scope (unused); index: field's index within the type
    INode *value;              // Default value (NULL if not initialized)
    INode *perm;               // Permission type (often mut or imm)
    FoldClause *fold;          // The field's fold clause, or NULL
    struct FieldDclNode *hop;  // On a folded copy: the field of this type it is reached through; NULL on a declared field
    Name *via;                 // On a type body's 'use' node: the method the body is lent through ('use str via view'); else NULL
    uint16_t vtblidx;          // field's index within the type's vtable
    uint32_t lifeslots;        // The slots of its struct's declared lifetimes it holds (lifeFieldSlots)
    uint8_t lifeknown;         // 'lifeslots' is settled
    uint8_t capblind;          // A closure's field: CapBlindNear/Far where its '()' signature gives nothing of what it lends
#define CapBlindNear 1         // the borrow the field is
#define CapBlindFar 2          // what the captured variable itself holds
    Name *via2;                // On a type body's 'use' node: a second lender ('use Array[T] via view, viewMut, viewUni'); which permission each lends is read from its return type
    Name *via3;                // ... and a third
    struct GenName *gen;       // Written in a '#each #f in #fields(T)' in a generic struct's braces, under a name made of the described field's (meta/fields.h): the instance has one of this per field of T. NULL on any other field
    INode *hashcond;           // Declared under a '#if' on a type parameter of its generic type: the condition ('where' clauses joined by '!', '&&', '||') an instance has the field under, or NULL (parsemeta.c)
} FieldDclNode;


FieldDclNode *newFieldDclNode(Name *namesym, INode *perm);

// Create an empty fold clause, positioned where the lexer is (the 'use')
FoldClause *newFoldClause();

// Create a new field node that is a copy of an existing one
INode *cloneFieldDclNode(CloneState *cstate, FieldDclNode *node);

void fieldDclPrint(FieldDclNode *fn);

// Name resolution of field declaration
void fieldDclNameRes(NameResState *pstate, FieldDclNode *node);

// Type check field declaration
void fieldDclTypeCheck(TypeCheckState *pstate, FieldDclNode *node);

// While a field's default is type checked: write "<Holder>'s default for <field>" into buf, return 1.
// Otherwise return 0. Names who asks a layout question that is refused (sizeofLayoutRefused)
int fieldDclDefaultAsking(char *buf, size_t size);

#endif
