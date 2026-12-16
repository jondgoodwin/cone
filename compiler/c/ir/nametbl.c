/** Names and Global Name Table.
 * @file
 *
 * The lexer generates symbolic, hashed tokens to speed up parsing matches (== vs. strcmp).
 * Every name is immutable and uniquely hashed based on its string characters.
 *
 * All names are hashed and stored in the global name table.
 * The name's table entry points to an allocated block that holds its current "value", computed hash and c-string.
 *
 * Dan Bernstein's djb algorithm is the hash function for strings, being fast and effective
 * The name table uses open addressing (vs. chaining) with quadratic probing (no Robin Hood).
 * The name table starts out large, but will double in size whenever it gets close to full.
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include "nametbl.h"
#include "memory.h"

#include <stdio.h>
#include <assert.h>
#include <string.h>

// Public globals
size_t gNameTblInitSize = 16384;    // Initial maximum number of unique names (must be power of 2)
unsigned int gNameTblUtil = 50;     // % utilization that triggers doubling of table

// Private globals
static Name **gNameTable = NULL;           // The name table array
static size_t gNameTblAvail = 0;           // Number of allocated name table slots (power of 2)
static size_t gNameTblCeil = 0;            // Ceiling that triggers table growth
static size_t gNameTblUsed = 0;            // Number of name table slots used

/** String hash function (djb: Dan Bernstein)
 * Ref: http://www.cse.yorku.ca/~oz/hash.html
 * Ref: http://www.partow.net/programming/hashfunctions/#AvailableHashFunctions
 * Would this help?: hash ^= hash >> 11; // Extra randomness for long names?
 */
#define nameHashFn(hash, strp, strl) \
{ \
    char *p; \
    size_t len = strl; \
    p = strp; \
    hash = 5381; \
    while (len--) \
        hash = ((hash << 5) + hash) ^ ((size_t)*p++); \
}

/** Modulo operation that calculates primary table entry from name's hash.
 * 'size' is always a power of 2 */
#define nameHashMod(hash, size) \
    (assert(((size)&((size)-1))==0), (size_t) ((hash) & ((size)-1)) )

/** Calculate index into name table for a name using linear probing
 * The table's slot at index is either empty or matches the provided name/hash
 */
#define nametblFindSlot(tblp, hash, strp, strl) \
{ \
    size_t tbli; \
    for (tbli = nameHashMod(hash, gNameTblAvail);;) { \
        Name *slot; \
        slot = gNameTable[tbli]; \
        if (slot==NULL || (slot->hash == hash && slot->namesz == strl && strncmp(strp, &slot->namestr, strl)==0)) \
            break; \
        tbli = nameHashMod(tbli + 1, gNameTblAvail); \
    } \
    tblp = &gNameTable[tbli]; \
}

/** Grow the name table, by either creating it or doubling its size */
void nametblGrow() {
    size_t oldTblAvail;
    Name **oldTable;
    size_t newTblMem;
    size_t oldslot;

    // Preserve old table info
    oldTable = gNameTable;
    oldTblAvail = gNameTblAvail;

    // Allocate and initialize new name table
    gNameTblAvail = oldTblAvail==0? gNameTblInitSize : oldTblAvail<<1;
    gNameTblCeil = (gNameTblUtil * gNameTblAvail) / 100;
    newTblMem = gNameTblAvail * sizeof(Name*);
    gNameTable = (Name**) memAllocBlk(newTblMem);
    memset(gNameTable, 0, newTblMem); // Fill with NULL pointers & 0s

    // Copy existing name slots to re-hashed positions in new table
    for (oldslot=0; oldslot < oldTblAvail; oldslot++) {
        Name **oldslotp, **newslotp;
        oldslotp = &oldTable[oldslot];
        if (*oldslotp) {
            char *strp;
            size_t strl, hash;
            Name *oldnamep = *oldslotp;
            strp = &oldnamep->namestr;
            strl = oldnamep->namesz;
            hash = oldnamep->hash;
            nametblFindSlot(newslotp, hash, strp, strl);
            *newslotp = *oldslotp;
        }
    }
    // memFreeBlk(oldTable);
}

/** Get pointer to interned Name in Global Name Table matching string. 
 * For unknown name, this allocates memory for the string and adds it to name table. */
Name *nametblFind(char *strp, size_t strl) {
    size_t hash;
    Name **slotp;

    // Hash provide string into table
    nameHashFn(hash, strp, strl);
    nametblFindSlot(slotp, hash, strp, strl);

    // If not already a name, allocate memory for string and add to table
    if (*slotp == NULL) {
        Name *newname;
        // Double table if it has gotten too full
        if (++gNameTblUsed >= gNameTblCeil) {
            nametblGrow();
            nametblFindSlot(slotp, hash, strp, strl);
        }

        // Allocate and populate name info
        *slotp = newname = memAllocBlk(sizeof(Name) + strl);
        memcpy(&newname->namestr, strp, strl);
        (&newname->namestr)[strl] = '\0';
        newname->hash = hash;
        newname->namesz = (unsigned char)strl;
        newname->node = NULL;        // Node not yet known
    }
    return *slotp;
}

/** A name that is not in the table, so that no source can spell it: the same
 * string written anywhere, back-ticked or not, is another Name. It reads as
 * its string in a diagnostic, and binds and hooks as any name does, since
 * bindings are by the Name, never by its string. The declarations an 'actor'
 * generates are named so (parseactor.c). */
Name *nametblPrivate(char *strp, size_t strl) {
    size_t hash;
    if (strl > 255)
        strl = 255;
    nameHashFn(hash, strp, strl);
    Name *newname = memAllocBlk(sizeof(Name) + strl);
    memcpy(&newname->namestr, strp, strl);
    (&newname->namestr)[strl] = '\0';
    newname->hash = hash;
    newname->namesz = (unsigned char)strl;
    newname->node = NULL;
    return newname;
}

// Return size of unused space for name table
size_t nametblUnused() {
    return (gNameTblAvail-gNameTblUsed)*sizeof(Name*);
}

// Initialize name table
void nametblInit() {
    nametblGrow();

    // Populate common symbols/names (see name.h)
    anonName = nametblFind("_", 1);
    tempName = nametblFind("-_", 2);
    tempLocalName = nametblFind("-temp", 5);
    matchAliasName = nametblFind("-bound", 6);
    payloadName = nametblFind("(payload)", 9);
    selfName = nametblFind("self", 4);
    staticLifeName = nametblFind("'static", 7);
    unknownBrandName = nametblFind("'=?", 3);
    selfTypeName = nametblFind("Self", 4);
    thisName = nametblFind("this", 4);
    cloneName = nametblFind("clone", 5);
    dropName = nametblFind("drop", 4);
    typeDropName = nametblFind("-drop", 5);
    enumEqName = nametblFind("-eq", 3);
    finalName = nametblFind("final", 5);
    enumFinalName = nametblFind("-final", 6);
    initName = nametblFind("init", 4);
    lazyName = nametblFind("lazy", 4);
    typeWordName = nametblFind("type", 4);
    yieldsName = nametblFind("yields", 6);
    endsName = nametblFind("ends", 4);
    nextName = nametblFind("next", 4);
    tagName = nametblFind("tag", 3);

    plusEqName = nametblFind("+=", 2);
    minusEqName = nametblFind("-=", 2);
    multEqName = nametblFind("*=", 2);
    divEqName = nametblFind("/=", 2);
    remEqName = nametblFind("%=", 2);
    orEqName = nametblFind("|=", 2);
    andEqName = nametblFind("&=", 2);
    xorEqName = nametblFind("^=", 2);
    shlEqName = nametblFind("<<=", 3);
    shrEqName = nametblFind(">>=", 3);
    lessDashName = nametblFind("<-", 2);

    plusName = nametblFind("+", 1);
    minusName = nametblFind("-", 1);
    istrueName = nametblFind("isTrue", 6);
    multName = nametblFind("*", 1);
    divName = nametblFind("/", 1);
    remName = nametblFind("%", 1);
    orName = nametblFind("|", 1);
    andName = nametblFind("&", 1);
    logicOrName = nametblFind("||", 2);
    logicAndName = nametblFind("&&", 2);
    xorName = nametblFind("^", 1);
    shlName = nametblFind("<<", 2);
    shrName = nametblFind(">>", 2);

    incrName = nametblFind("++", 2);
    decrName = nametblFind("--", 2);
    incrPostName = nametblFind("+++", 3);
    decrPostName = nametblFind("---", 3);

    eqName = nametblFind("==", 2);
    neName = nametblFind("!=", 2);
    sameName = nametblFind("===", 3);
    notSameName = nametblFind("!==", 3);
    leName = nametblFind("<=", 2);
    ltName = nametblFind("<", 1);
    geName = nametblFind(">=", 2);
    gtName = nametblFind(">", 1);
    threeWayName = nametblFind("<=>", 3);

    parensName = nametblFind("()", 2);
    indexName = nametblFind("[]", 2);
    refIndexName = nametblFind("&[]", 3);

    optionName = nametblFind("Option", 6);
    fromName = nametblFind("from", 4);
    parseName = nametblFind("parse", 5);
    tryFromName = nametblFind("tryFrom", 7);
    selectName = nametblFind("select", 6);
    joinName = nametblFind("join", 4);
    hashName = nametblFind("hash", 4);
    hashTraitName = nametblFind("Hash", 4);
    eqTraitName = nametblFind("Eq", 2);
    cloneTraitName = nametblFind("Clone", 5);
    defaultTraitName = nametblFind("Default", 7);
    serializeTraitName = nametblFind("Serialize", 9);
    deserializeTraitName = nametblFind("Deserialize", 11);
    hasherName = nametblFind("Hasher", 6);
    iteratorTraitName = nametblFind("Iterator", 8);
    writeU64Name = nametblFind("writeU64", 8);
    ofName = nametblFind("of", 2);
    fillName = nametblFind("fill", 4);
    lenName = nametblFind("len", 3);
    capacityName = nametblFind("capacity", 8);
    nextName = nametblFind("next", 4);
    iterName = nametblFind("iter", 4);
    parallelName = nametblFind("parallel", 8);
    splitName = nametblFind("split", 5);
    someName = nametblFind("Some", 4);
    noneName = nametblFind("None", 4);
    resultName = nametblFind("Result", 6);
    okName = nametblFind("Ok", 2);
    errorVariantName = nametblFind("Err", 3);
    reportName = nametblFind("report", 6);

    allocMethodName = nametblFind("alloc", 5);
    allocImmMethodName = nametblFind("allocImm", 8);
    allocRegionMethodName = nametblFind("allocRegion", 11);
    initMethodName = nametblFind("init", 4);
    aliasRefMethodName = nametblFind("aliasRef", 8);
    aliasCheckMethodName = nametblFind("aliasCheck", 10);
    dealiasRefMethodName = nametblFind("dealiasRef", 10);
    freeMethodName = nametblFind("free", 4);
    markMethodName = nametblFind("mark", 4);
    writeBarrierMethodName = nametblFind("writeBarrier", 12);
    regionRefName = nametblFind("RegionRef", 9);
    tracedTraitName = nametblFind("Traced", 6);
    threadSafeTraitName = nametblFind("ThreadSafe", 10);
    actorLocalTraitName = nametblFind("ActorLocal", 10);
    moveTraitName = nametblFind("Move", 4);
    copyTraitName = nametblFind("Copy", 4);
    shapeChangingTraitName = nametblFind("ShapeChanging", 13);
    noLoanMutTraitName = nametblFind("NoLoanMut", 9);
    noLoanReadTraitName = nametblFind("NoLoanRead", 10);
    carriesRegionTraitName = nametblFind("CarriesRegion", 13);
    erasedName = nametblFind("Erased", 6);
    gcTraceElementsTraitName = nametblFind("GcTraceElements", 15);
    gcTraceElementsMethodName = nametblFind("gcTraceElements", 15);
    visitMethodName = nametblFind("visit", 5);
    atomicValueTraitName = nametblFind("AtomicValue", 11);
    soaLayoutTraitName = nametblFind("SoaLayout", 9);
    integerTraitName = nametblFind("Integer", 7);
    floatTraitName = nametblFind("Float", 5);
    signedTraitName = nametblFind("Signed", 6);
    unsignedTraitName = nametblFind("Unsigned", 8);
    numericTraitName = nametblFind("Numeric", 7);
    pointerTraitName = nametblFind("Pointer", 7);
    sendableTraitName = nametblFind("Sendable", 8);
    shareableTraitName = nametblFind("Shareable", 9);
    shapeKeepingTraitName = nametblFind("ShapeKeeping", 12);
    sizedTraitName = nametblFind("Sized", 5);
    dynSizedTraitName = nametblFind("DynSized", 8);
    immutableTraitName = nametblFind("Immutable", 9);
    strTypeName = nametblFind("str", 3);
    cstrTypeName = nametblFind("cstr", 4);
    cstrPtrFieldName = nametblFind("p", 1);
    lockPermTraitName = nametblFind("LockPermission", 14);
    acquireMutMethodName = nametblFind("acquireMut", 10);
    releaseMutMethodName = nametblFind("releaseMut", 10);
    acquireReadMethodName = nametblFind("acquireRead", 11);
    releaseReadMethodName = nametblFind("releaseRead", 11);
}


// ************************ Name table hook *******************************

// Resolving name references to their scope-correct name definition can get complicated.
// One approach involves the equivalent of a search path, walking backwards through
// lexically-nested namespaces to find the first name that matches. This approach
// can take time, as it may involve a fair amount of linear searching.
// Using tries can improve performance over linear searching, to some degree.
//
// Name hooking is a performant alternative to tries or search paths. When a namespace
// context comes into being, its names are "hooked" into the global symbol table,
// replacing the appropriate IR node with the current one for that name.
// Since all names are memoized symbols, there is no search (linear or otherwise).
// The node you want is already attached to the name. When the scope ends,
// the name's node is unhooked and replaced with the saved node from an earlier scope.
//
// Name hooking is particularly valuable for name resolution.
// However, it is also used during parsing for modules, who need
// to resolve permissions and allocators for correct syntactic decoding.
//
// Hooking uses a LIFO stack of hook tables that preserve the old name/node pairs
// for later restoration when unhooking. Hook tables are reused (for performance)
// and will grow as needed.

// An entry for preserving the node that was in global name table for the name
typedef struct {
    INode *node;         // The previous node to restore on pop
    Name *name;          // The name the node was indexed as
} HookTableEntry;

typedef struct {
    HookTableEntry *hooktbl;
    uint32_t size;
    uint32_t alloc;
} HookTable;

HookTable *gHookTables = NULL;
int gHookTablePos = -1;
int gHookTableSize = 0;

// Create a new hooked context for name/node associations
void nametblHookPush() {

    ++gHookTablePos;

    // Ensure we have a large enough area for HookTable pointers
    if (gHookTableSize == 0) {
        gHookTableSize = 32;
        gHookTables = (HookTable*)memAllocBlk(gHookTableSize * sizeof(HookTable));
        memset(gHookTables, 0, gHookTableSize * sizeof(HookTable));
        gHookTablePos = 0;
    }
    else if (gHookTablePos >= gHookTableSize) {
        // Double table size, copying over old data
        HookTable *oldtable = gHookTables;
        int oldsize = gHookTableSize;
        gHookTableSize <<= 1;
        gHookTables = (HookTable*)memAllocBlk(gHookTableSize * sizeof(HookTable));
        memset(gHookTables, 0, gHookTableSize * sizeof(HookTable));
        memcpy(gHookTables, oldtable, oldsize * sizeof(HookTable));
    }

    HookTable *table = &gHookTables[gHookTablePos];

    // Allocate a new HookTable, if we don't have one allocated yet
    if (table->alloc == 0) {
        table->alloc = gHookTablePos == 0 ? 128 : 32;
        table->hooktbl = (HookTableEntry *)memAllocBlk(table->alloc * sizeof(HookTableEntry));
        memset(table->hooktbl, 0, table->alloc * sizeof(HookTableEntry));
    }
    // Let's re-use the one we have
    else
        table->size = 0;
}

// Double the size of the current hook table
void nametblHookGrow() {
    HookTable *tablemeta = &gHookTables[gHookTablePos];
    HookTableEntry *oldtable = tablemeta->hooktbl;
    int oldsize = tablemeta->alloc;
    tablemeta->alloc <<= 1;
    tablemeta->hooktbl = (HookTableEntry *)memAllocBlk(tablemeta->alloc * sizeof(HookTableEntry));
    memset(tablemeta->hooktbl, 0, tablemeta->alloc * sizeof(HookTableEntry));
    memcpy(tablemeta->hooktbl, oldtable, oldsize * sizeof(HookTableEntry));
}

// Hook a name + node in the current hooktable
void nametblHookNode(Name *name, INode *node) {
    // Only hook if we have a hook table (we don't for core lib)
    if (gHookTableSize > 0) {
        HookTable *tablemeta = &gHookTables[gHookTablePos];
        if (tablemeta->size + 1 >= tablemeta->alloc)
            nametblHookGrow();
        HookTableEntry *entry = &tablemeta->hooktbl[tablemeta->size++];
        entry->node = name->node; // Save previous node
        entry->name = name;
    }
    name->node = node; // Plug in new node
}

// Hook all of a namespace's names and nodes in the current hooktable
void nametblHookNamespace(Namespace *ns) {
    namespaceFor(ns) {
        NameNode *nn = &ns->namenodes[__i];
        if (nn->name == NULL)
            continue;
        nametblHookNode(nn->name, nn->node);
    }
}

// Hide, in the current hooktable, every name the hooktables beneath it hooked:
// each is given back the node it had before the first of them hooked it, so
// that none of what those tables hold is in reach until this table is popped.
// Each name is hooked once, however many tables beneath hooked it. The
// first walk saves each name's current node, marking it so a name met again is
// not saved twice; the second writes back the oldest saved node, which, since
// both walk newest first, is the last one written.
void nametblHookHideBelow() {
    static char hidden;
    INode *mark = (INode*)&hidden;
    int pos;
    uint32_t cnt;
    for (pos = gHookTablePos - 1; pos >= 0; --pos) {
        HookTable *table = &gHookTables[pos];
        for (cnt = table->size; cnt--; ) {
            HookTableEntry *entry = &table->hooktbl[cnt];
            if (entry->name->node != mark)
                nametblHookNode(entry->name, mark);
        }
    }
    for (pos = gHookTablePos - 1; pos >= 0; --pos) {
        HookTable *table = &gHookTables[pos];
        for (cnt = table->size; cnt--; ) {
            HookTableEntry *entry = &table->hooktbl[cnt];
            entry->name->node = entry->node;
        }
    }
}

// Unhook all names in current hooktable, then revert to the prior hooktable.
// Last entry first: a name hooked twice in one table is left with what it had
// before the first of them.
void nametblHookPop() {
    HookTable *tablemeta = &gHookTables[gHookTablePos];
    uint32_t cnt = tablemeta->size;
    while (cnt--) {
        HookTableEntry *entry = &tablemeta->hooktbl[cnt];
        entry->name->node = entry->node;
    }
    --gHookTablePos;
}
