/** heapregion - the heap's region, the one every collection points to by default
 * @file
 *
 * A growable collection gets, grows and gives back its block through a region
 * (core's 'MemRegion': four functions handed the region itself: alloc, resize,
 * release, and the size an alloc gives, here always what was asked). This is the
 * heap's, a static object that is always there, so a collection made without a
 * region points to it and is never null-checked: its functions forward to the
 * raw blocks layer (core's 'RawBlocks', rawblocks.cone), and nothing more. Cone
 * cannot define it, because a global may be initialised only by a literal and
 * these are function addresses.
 *
 * core's 'heapRegion()' answers its address, and 'cone_heapRegion' is what
 * makes the linker take this object out of conestd.lib: a program that
 * constructs a collection names it.
 *
 * The layout is core's MemRegion: four function pointers, in this order.
 *
 * This source file is part of the Cone Programming Language C compiler
 * See Copyright Notice in conec.h
*/

#include <stddef.h>

struct ConeRegion;

struct ConeRegion {
    void *(*alloc)(struct ConeRegion *r, size_t bytes, size_t align);
    void *(*resize)(struct ConeRegion *r, void *block, size_t oldBytes, size_t newBytes, size_t align);
    void (*release)(struct ConeRegion *r, void *block, size_t bytes);
    size_t (*size)(struct ConeRegion *r, size_t bytes, size_t align);
};

// The raw blocks layer (rawblocks.cone), a C-named module: each is a C symbol
void *cone_rawBlockAlloc(size_t bytes, size_t align);
void *cone_rawBlockResize(void *block, size_t oldBytes, size_t newBytes, size_t align);
void cone_rawBlockRelease(void *block);

static void *heapAlloc(struct ConeRegion *r, size_t bytes, size_t align) {
    (void)r;
    return cone_rawBlockAlloc(bytes, align);
}

static void *heapResize(struct ConeRegion *r, void *block, size_t oldBytes, size_t newBytes, size_t align) {
    (void)r;
    return cone_rawBlockResize(block, oldBytes, newBytes, align);
}

static void heapRelease(struct ConeRegion *r, void *block, size_t bytes) {
    (void)r; (void)bytes;
    cone_rawBlockRelease(block);
}

// The heap gives exactly what is asked, unless the trial setting CONE_HEAP_CLASS_SIZE=1 is in the environment
// (read once, off by default) and the program links cnmalloc: then the answer is the size of the cell cnmalloc's
// malloc hands out for that request (its small classes; larger requests and 0 answer as asked). That is within
// core's 'size' promise: at least 'bytes', stable, idempotent (a class size is its own class's size) and never
// falling. cnmalloc exports 'cnmalloc_sizeFor' from the executable (shim/cn_shim.c), found by GetProcAddress (Windows) or
// dlsym(RTLD_DEFAULT) (Linux, row 550) as the actors runtime finds its worker calls; a program without cnmalloc finds nothing and stays exact (row 451).
//
// What was found is one word, 'sizeFn': null until looked up, then the function to answer with ('exactSize' when there
// is nothing else), published with release and read with acquire. Being one word, no thread can see "looked up" without
// the answer (two flags, unordered, let it on arm64). Threads that find it null together each look, and store the same.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
// Linux (cnmalloc row 550): the same lookup as dlsym(RTLD_DEFAULT = 0, ...), which finds the executable's own export when
// congo's link exports the shim's cnmalloc_* names (--dynamic-list). Looked up only when the setting is on, and the name
// is there when the shim is linked, so a lookup that would make glibc allocate is made only by a program that has the
// setting on without the shim (one allocation, through glibc's own malloc).
#include <stdlib.h>
void *dlsym(void *handle, const char *name);
#endif
typedef size_t (*SizeFn)(size_t);

static size_t exactSize(size_t bytes) { return bytes; }

static SizeFn findSizeFn(void) {
    SizeFn found = 0;
#ifdef _WIN32
    char v[8];
    if (GetEnvironmentVariableA("CONE_HEAP_CLASS_SIZE", v, sizeof v) == 1 && v[0] == '1')
        found = (SizeFn)(void (*)(void))GetProcAddress(GetModuleHandleA(0), "cnmalloc_sizeFor");
#else
    const char *v = getenv("CONE_HEAP_CLASS_SIZE");
    if (v && v[0] == '1' && v[1] == 0)
        found = (SizeFn)dlsym(0, "cnmalloc_sizeFor");
#endif
    return found ? found : exactSize;
}

#ifdef _WIN32
static void *volatile sizeFn;
static SizeFn loadSizeFn(void) { return (SizeFn)ReadPointerAcquire(&sizeFn); }
static void publishSizeFn(SizeFn f) { WritePointerRelease(&sizeFn, (void *)f); }
#else
static SizeFn sizeFn;
static SizeFn loadSizeFn(void) { return __atomic_load_n(&sizeFn, __ATOMIC_ACQUIRE); }
static void publishSizeFn(SizeFn f) { __atomic_store_n(&sizeFn, f, __ATOMIC_RELEASE); }
#endif

static size_t heapSize(struct ConeRegion *r, size_t bytes, size_t align) {
    (void)r; (void)align;
    SizeFn f = loadSizeFn();
    if (!f) {
        f = findSizeFn();
        publishSizeFn(f);
    }
    return f(bytes);
}

// core's `extern mut cone_heapRegion MemRegion` is this object. A Cone module that
// is not C-named spells the symbol of any global, 'extern' ones too, '_C' and
// its path (compiler/c/ir/name.c, nameSymbol): here the module 'core' and the
// 15 characters of 'cone_heapRegion'. Rename one and the other fails to link.
struct ConeRegion _CNvC4core15cone_heapRegion = { heapAlloc, heapResize, heapRelease, heapSize };
