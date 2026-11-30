/*===-- sched_tag.h - Source-level Scheduling Instrumentation -------------===*\
|*                                                                            *|
|* This header provides the token-based tag API (begin/end), the memory /     *|
|* atomic set helpers (add/clear), and the compatibility `sched_tag_set`      *|
|* writer plus the `sched_tag_get` / `sched_tag_test_magic` readers.          *|
|*                                                                            *|
|* Data model: each thread's tags live in a 64-byte slot inside kernel-owned  *|
|* pages. The first use on a thread registers it via                          *|
|* prctl(PR_SET_SCHED_HINT, &word) and caches the backfilled slot address in  *|
|* TLS. The kernel stamps the slot header; this side only writes payloads.    *|
|*                                                                            *|
|* Tag semantics:                                                             *|
|*  unshared/atomic/handoff magic words are exact 64-bit identity keys        *|
|*  memory magic words are locality keys (local sketch + global identity)     *|
|*  unshared      current lock, begin/end (nest by token)                     *|
|*  atomic_dense exact atomic-variable set hash, accumulate + clear/restore   *|
|*  memory        hot-page locality + read/write mode, begin/end              *|
|*  handoff       current synchronous handoff object, begin/end               *|
|*                                                                            *|
|* API shape: every magic-bearing *_begin() takes its key FIRST. Pass NULL    *|
|* (pointer form) or 0 (id form) to start an empty set or an active tag with  *|
|* no key. The _id variant takes a 64-bit static key instead of a pointer.    *|
|* Every *_add()/*_clear() returns true only if it changed the tag payload; a *|
|* false result means the mechanism is unavailable, the key was empty, the    *|
|* tag was not active, or the key scope did not match.                        *|
|*                                                                            *|
|* Usage Examples:                                                            *|
|*  1. unshared: current lock, nest-safe:                                     *|
|*     struct sched_tag_unshared t = sched_tag_unshared_begin(&my_mutex);     *|
|*     critical_section();                                                    *|
|*     sched_tag_unshared_end(&t);                                            *|
|*                                                                            *|
|*  2. atomic set: seed at begin, add the rest, then end:                     *|
|*     struct sched_tag_atomic t = sched_tag_atomic_begin(&counter_a);        *|
|*     sched_tag_atomic_add(&counter_b);                                      *|
|*     lock_free_region();                                                    *|
|*     sched_tag_atomic_end(&t);                                              *|
|*                                                                            *|
|*  3. memory local: seed at begin, add more pages, then end:                 *|
|*     struct sched_tag_memory t =                                            *|
|*         sched_tag_memory_begin(&page, SCHED_HINT_MEMORY_WRITE_HEAVY);      *|
|*     sched_tag_memory_add(&another_hot_page);                               *|
|*     sched_tag_memory_end(&t);                                              *|
|*                                                                            *|
|*  4. handoff: current synchronous handoff object:                           *|
|*     struct sched_tag_handoff t = sched_tag_handoff_begin(&q);              *|
|*     recv(q, ...);                                                          *|
|*     sched_tag_handoff_end(&t);                                             *|
|*                                                                            *|
|*  5. Cross-process / global identity (all magic tags have an _id variant):  *|
|*     struct sched_tag_unshared t = sched_tag_unshared_begin_id(0xDEADBEEF); *|
|*     ...                                                                    *|
|*     sched_tag_unshared_end(&t);                                            *|
|*                                                                            *|
|*  6. Read back / probe (the raw struct is never exposed):                   *|
|*     uint8_t v    = sched_tag_get(UNSHARED);                                *|
|*     bool    same = sched_tag_test_magic(UNSHARED, &my_mutex);              *|
|*                                                                            *|
|* Hints are sampled at scheduling hooks. A hint is only observed if it is    *|
|* active at a hook. Short userspace-only regions may never be observed.      *|
|* Hints are advisory and must not be used for correctness.                   *|
\*===----------------------------------------------------------------------===*/

/*
 * Link users of this header with the library `libsched_tag.a`: it owns the
 * single per-thread registration, slot cache, process salt, and fork hook,
 * and this header is the inline API over it. A program that never uses tags
 * never references it, so the linker does not pull it in.
 */

#ifndef SCHED_TAG_H
#define SCHED_TAG_H

#include "sched_hint.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Tag types corresponding to sched_hint fields */
typedef enum {
    COMPUTE_DENSE,
    MEMORY_DENSE,
    ATOMIC_DENSE,
    UNSHARED,
    HANDOFF
} sched_tag_type_t;

struct sched_tag_compute {
    uint8_t state;
};

struct sched_tag_memory {
    uint64_t magic;
    uint8_t  state;
};

struct sched_tag_atomic {
    uint64_t magic;
    uint8_t  state;
};

struct sched_tag_unshared {
    uint64_t magic;
    uint8_t  state;
};

struct sched_tag_handoff {
    uint64_t magic;
    uint8_t  state;
};

/*
 * Scoped tag API.
 *
 * All magic-bearing *_begin() functions take the key first; any tag-specific
 * state (memory mode) follows it. The pointer form hashes the object
 * identity, the _id form takes a ready 64-bit static key.
 */
static inline struct sched_tag_compute sched_tag_compute_begin(uint8_t mask);
static inline void sched_tag_compute_end(struct sched_tag_compute *t);

static inline struct sched_tag_memory
sched_tag_memory_begin(const void *page, uint8_t state);
static inline struct sched_tag_memory
sched_tag_memory_begin_id(uint64_t id, uint8_t state);
static inline bool sched_tag_memory_add(const void *addr);
static inline bool sched_tag_memory_add_id(uint64_t id);
static inline bool sched_tag_memory_clear(void);
static inline void sched_tag_memory_end(struct sched_tag_memory *t);

static inline struct sched_tag_unshared
sched_tag_unshared_begin(const void *lock);
static inline struct sched_tag_unshared
sched_tag_unshared_begin_id(uint64_t id);
static inline void sched_tag_unshared_end(struct sched_tag_unshared *t);

static inline struct sched_tag_atomic
sched_tag_atomic_begin(const void *var);
static inline struct sched_tag_atomic
sched_tag_atomic_begin_id(uint64_t id);
static inline bool sched_tag_atomic_add(const void *var);
static inline bool sched_tag_atomic_add_id(uint64_t id);
static inline bool sched_tag_atomic_clear(void);
static inline void sched_tag_atomic_end(struct sched_tag_atomic *t);

static inline struct sched_tag_handoff
sched_tag_handoff_begin(const void *handoff);
static inline struct sched_tag_handoff
sched_tag_handoff_begin_id(uint64_t id);
static inline void sched_tag_handoff_end(struct sched_tag_handoff *t);

/* Readers / probes */
static inline uint8_t sched_tag_get(sched_tag_type_t type);
static inline bool sched_tag_test_key(sched_tag_type_t type, uint64_t key);
static inline bool sched_tag_test_magic(sched_tag_type_t type, const void *ptr);
static inline bool sched_tag_test_magic_id(sched_tag_type_t type, uint64_t id);

/* Key helpers */
static inline uint64_t sched_tag_hash64(uint64_t x);
static inline uint64_t sched_tag_key_ptr(const void *ptr);
static inline uint64_t sched_tag_key_id(uint64_t id);
static inline uint64_t sched_tag_global_id(uint64_t dev, uint64_t ino);

/* The compatibility sched_tag_set() is defined below. */

/*
 * Per-thread slot cache, defined once in the library (libsched_tag).
 * Shared by every translation unit, so all writers and readers hit the same
 * cell for the current thread.
 *
 * NULL                   — not yet registered (first use registers)
 * __SCHED_HINT_DISABLED  — registration failed; give up for this thread
 * otherwise              — this thread's live slot
 */
extern __thread struct sched_hint *__sched_hint_ptr
    __attribute__((tls_model("initial-exec")));

/* Cache value for "registration failed, stop trying". Real slots are
 * 64-byte aligned userspace addresses, so 1 can never be one. */
#define __SCHED_HINT_DISABLED ((struct sched_hint *)1)

/*
 * Per-process hash salt, defined once in the library and initialized by its
 * constructor. All threads in the process share it. Pointer keys are only
 * meaningful inside this process; use the _id variants for cross-process
 * global identities.
 */
extern uint64_t __sched_tag_process_salt;

/*
 * Register the calling thread and return its slot, or NULL on failure.
 * Defined once in the library (libsched_tag). Idempotent kernel-side,
 * but we call it at most once per thread: on failure the cache settles on the
 * disabled sentinel — permanent for this thread, since retrying would only win
 * back a rare ENOMEM and would cost a failed prctl per tag write on kernels
 * without support.
 *
 * The magic/version read doubles as the pre-touch: it faults the slot's page
 * in once, here in the cold path, instead of inside the first tagged region —
 * and it doubles as an ABI check: a mismatched header means the kernel's
 * struct layout may differ from this build's, so refuse to write.
 */
extern struct sched_hint *__sched_hint_register(void);

/*
 * Internal: this thread's slot, shared by the tag readers and writers.
 * Deliberately NOT exposed: handing out the raw slot would let callers touch
 * the kernel-stamped header or any field, so the only public surface is the
 * typed tag API below. Lazy-registers on first use. A cache value <= 1
 * is never a slot (slots are 64-byte aligned): NULL = first use,
 * __SCHED_HINT_DISABLED = gave up. Returns NULL when the mechanism is
 * unavailable (kernel without sched_hint support, or ABI mismatch).
 */
static inline struct sched_hint *__sched_hint_slot(void)
{
    struct sched_hint *h = __sched_hint_ptr;
    if ((uintptr_t)h <= 1)
        return h ? NULL : __sched_hint_register();
    return h;
}

/*
 * Exact identity keys.
 *
 *   pointer key : hash64(ptr ^ per-process salt)
 *   static key  : hash64(id), or sched_tag_global_id(dev, ino)
 *
 * A null pointer / zero id maps to 0, which means "no key / no info".
 * hash64 is a stable non-cryptographic 64-bit hash. One odd-constant multiply
 * plus an xor-fold keeps it a bijection (different inputs cannot collide), while
 * the dependency chain stays short (~5 cycles) and independent pointers can be
 * hashed in parallel. Its arithmetic must match any cross-process producer of
 * the same static id.
 *
 * The _id entry points below take an already-derived 64-bit static key. If you
 * start from a raw integer identity, hash it first with sched_tag_key_id();
 * if you start from (st_dev, st_ino), use sched_tag_global_id().
 */
#define SCHED_TAG_HASH_MULT 0x9E3779B97F4A7C15ULL

static inline uint64_t sched_tag_hash64(uint64_t x) {
    x *= SCHED_TAG_HASH_MULT;
    x ^= x >> 32;
    return x;
}

static inline uint64_t sched_tag_key_ptr(const void *ptr) {
    if (!ptr)
        return 0;
    return sched_tag_hash64((uint64_t)(uintptr_t)ptr ^
                            __sched_tag_process_salt);
}

static inline uint64_t sched_tag_key_id(uint64_t id) {
    return id ? sched_tag_hash64(id) : 0;
}

static inline uint64_t sched_tag_global_id(uint64_t dev, uint64_t ino) {
    if (!ino)
        return 0;
    return sched_tag_hash64(dev ^ (ino * SCHED_TAG_HASH_MULT));
}

#define SCHED_TAG_PAGE_SHIFT 12

static inline uint64_t __sched_tag_memory_page_key(const void *addr)
{
    uint64_t page;

    if (!addr)
        return 0;
    page = (uint64_t)(uintptr_t)addr >> SCHED_TAG_PAGE_SHIFT;
    return sched_tag_hash64(page ^ __sched_tag_process_salt);
}

/* ------------------------------------------------------------------------- */
/* compute_dense: execution-resource mask, overwrite + restore                */
/* ------------------------------------------------------------------------- */

static inline struct sched_tag_compute
sched_tag_compute_begin(uint8_t mask)
{
    struct sched_tag_compute t = {0};
    struct sched_hint *h = __sched_hint_slot();

    if (!h)
        return t;
    t.state = h->compute_dense;
    h->compute_dense = mask;
    return t;
}

static inline void sched_tag_compute_end(struct sched_tag_compute *t)
{
    struct sched_hint *h;

    if (!t)
        return;
    h = __sched_hint_slot();
    if (!h)
        return;
    h->compute_dense = t->state;
    t->state = 0;
}

/* ------------------------------------------------------------------------- */
/* unshared: current lock, overwrite + restore                                */
/* ------------------------------------------------------------------------- */

static inline struct sched_tag_unshared
__sched_tag_unshared_begin_key(uint64_t key, uint8_t state)
{
    struct sched_tag_unshared t = {0};
    struct sched_hint *h = __sched_hint_slot();

    if (!h)
        return t;
    t.magic = h->unshared_magic;
    t.state = h->unshared;
    h->unshared = state;
    h->unshared_magic = key;
    return t;
}

static inline struct sched_tag_unshared
sched_tag_unshared_begin(const void *lock)
{
    return __sched_tag_unshared_begin_key(sched_tag_key_ptr(lock),
                                          SCHED_HINT_UNSHARED_HELD);
}

static inline struct sched_tag_unshared
sched_tag_unshared_begin_id(uint64_t id)
{
    return __sched_tag_unshared_begin_key(id,
                                          SCHED_HINT_UNSHARED_HELD |
                                          SCHED_HINT_UNSHARED_GLOBAL);
}

static inline void sched_tag_unshared_end(struct sched_tag_unshared *t)
{
    struct sched_hint *h;

    if (!t)
        return;
    h = __sched_hint_slot();
    if (!h)
        return;
    h->unshared = t->state;
    h->unshared_magic = t->magic;
    t->magic = 0;
    t->state = 0;
}

/* ------------------------------------------------------------------------- */
/* atomic_dense: exact set identity, accumulate + clear/restore              */
/* ------------------------------------------------------------------------- */

static inline struct sched_tag_atomic
__sched_tag_atomic_begin_key(uint64_t key, uint8_t state)
{
    struct sched_tag_atomic t = {0};
    struct sched_hint *h = __sched_hint_slot();

    if (!h)
        return t;
    t.magic = h->atomic_magic;
    t.state = h->atomic_dense;
    h->atomic_dense = state;
    h->atomic_magic = key;
    return t;
}

static inline struct sched_tag_atomic
sched_tag_atomic_begin(const void *var)
{
    /* The key seeds the set; add_atomic() extends it (do not re-add the
     * same key, XOR would cancel it). NULL starts with an empty set. */
    return __sched_tag_atomic_begin_key(sched_tag_key_ptr(var),
                                        SCHED_HINT_ATOMIC_DENSE);
}

static inline struct sched_tag_atomic
sched_tag_atomic_begin_id(uint64_t id)
{
    return __sched_tag_atomic_begin_key(id,
                                        SCHED_HINT_ATOMIC_DENSE |
                                        SCHED_HINT_ATOMIC_GLOBAL);
}

static inline bool sched_tag_atomic_add_key(uint64_t key)
{
    struct sched_hint *h = __sched_hint_slot();

    if (!h || !key)
        return false;
    if (!(h->atomic_dense & SCHED_HINT_ATOMIC_DENSE))
        return false;
    if (h->atomic_dense & SCHED_HINT_ATOMIC_GLOBAL)
        return false;
    /* XOR is commutative, so set order does not matter. Each variable must
     * be added exactly once per region (callers should deduplicate). */
    h->atomic_magic ^= key;
    return true;
}

static inline bool sched_tag_atomic_add(const void *var)
{
    return sched_tag_atomic_add_key(sched_tag_key_ptr(var));
}

static inline bool sched_tag_atomic_add_id(uint64_t id)
{
    struct sched_hint *h = __sched_hint_slot();

    if (!h || !id)
        return false;
    if (!(h->atomic_dense & SCHED_HINT_ATOMIC_DENSE))
        return false;
    if (!(h->atomic_dense & SCHED_HINT_ATOMIC_GLOBAL))
        return false;
    h->atomic_magic ^= id;
    return true;
}

static inline bool sched_tag_atomic_clear(void)
{
    struct sched_hint *h = __sched_hint_slot();
    bool had_data;

    if (!h)
        return false;
    had_data = h->atomic_dense != SCHED_HINT_ATOMIC_NONE ||
               h->atomic_magic != 0;
    h->atomic_dense = SCHED_HINT_ATOMIC_NONE;
    h->atomic_magic = 0;
    return had_data;
}

static inline void sched_tag_atomic_end(struct sched_tag_atomic *t)
{
    struct sched_hint *h;

    if (!t)
        return;
    h = __sched_hint_slot();
    if (!h)
        return;
    h->atomic_dense = t->state;
    h->atomic_magic = t->magic;
    t->magic = 0;
    t->state = 0;
}

/* ------------------------------------------------------------------------- */
/* memory_dense: shared-memory locality + read/write mode                     */
/*                                                                           */
/* local  : memory_magic is a set hash over hot pages                         */
/* global : memory_magic is a cross-process object identity                   */
/* ------------------------------------------------------------------------- */

static inline struct sched_tag_memory
__sched_tag_memory_begin_key(uint64_t key, uint8_t state)
{
    struct sched_tag_memory t = {0};
    struct sched_hint *h = __sched_hint_slot();

    if (!h)
        return t;
    t.state = h->memory_dense;
    t.magic = h->memory_magic;
    h->memory_dense = state;
    h->memory_magic = key;
    return t;
}

static inline struct sched_tag_memory
sched_tag_memory_begin(const void *page, uint8_t state)
{
    state &= SCHED_HINT_MEMORY_READ_MOSTLY | SCHED_HINT_MEMORY_WRITE_HEAVY;
    /* The page seeds the local set; add_memory() extends it (do not re-add
     * the same page, XOR would cancel it). NULL starts with no key.
     * state == NONE clears both fields. */
    return __sched_tag_memory_begin_key(state ?
                                        __sched_tag_memory_page_key(page) : 0,
                                        state);
}

static inline struct sched_tag_memory
sched_tag_memory_begin_id(uint64_t id, uint8_t state)
{
    state &= SCHED_HINT_MEMORY_READ_MOSTLY | SCHED_HINT_MEMORY_WRITE_HEAVY;
    return __sched_tag_memory_begin_key(state ? id : 0,
                                        state ? (state |
                                                 SCHED_HINT_MEMORY_GLOBAL) :
                                                SCHED_HINT_MEMORY_NONE);
}

static inline bool sched_tag_memory_add(const void *addr)
{
    struct sched_hint *h = __sched_hint_slot();
    uint64_t key;

    if (!h || !addr)
        return false;
    if (!(h->memory_dense & (SCHED_HINT_MEMORY_READ_MOSTLY |
                             SCHED_HINT_MEMORY_WRITE_HEAVY)))
        return false;
    if (h->memory_dense & SCHED_HINT_MEMORY_GLOBAL)
        return false;
    key = __sched_tag_memory_page_key(addr);
    if (!key)
        return false;
    h->memory_magic ^= key;
    return true;
}

static inline bool sched_tag_memory_add_id(uint64_t id)
{
    struct sched_hint *h = __sched_hint_slot();

    if (!h || !id)
        return false;
    if (!(h->memory_dense & (SCHED_HINT_MEMORY_READ_MOSTLY |
                             SCHED_HINT_MEMORY_WRITE_HEAVY)))
        return false;
    if (!(h->memory_dense & SCHED_HINT_MEMORY_GLOBAL))
        return false;
    h->memory_magic ^= id;
    return true;
}

static inline bool sched_tag_memory_clear(void)
{
    struct sched_hint *h = __sched_hint_slot();
    bool had_data;

    if (!h)
        return false;
    had_data = h->memory_dense != SCHED_HINT_MEMORY_NONE ||
               h->memory_magic != 0;
    h->memory_dense = SCHED_HINT_MEMORY_NONE;
    h->memory_magic = 0;
    return had_data;
}

static inline void sched_tag_memory_end(struct sched_tag_memory *t)
{
    struct sched_hint *h;

    if (!t)
        return;
    h = __sched_hint_slot();
    if (!h)
        return;
    h->memory_dense = t->state;
    h->memory_magic = t->magic;
    t->state = 0;
    t->magic = 0;
}

/* ------------------------------------------------------------------------- */
/* handoff: synchronous handoff object, begin/end                            */
/*                                                                           */
/* The object can be a pipe, queue, socket, channel, ring buffer, futex,     */
/* eventfd, or any other object through which work/control is passed to a    */
/* peer. Both sides use the same magic. The scheduler sees only              */
/* (handoff, handoff_magic); the type is irrelevant.                         */
/* ------------------------------------------------------------------------- */

static inline struct sched_tag_handoff
__sched_tag_handoff_begin_key(uint64_t key, uint8_t flags)
{
    struct sched_tag_handoff t = {0};
    struct sched_hint *h = __sched_hint_slot();

    if (!h)
        return t;
    t.magic = h->handoff_magic;
    t.state = h->handoff;

    /*
     * Write the key before ACTIVE so a sampling reader is less likely to see
     * ACTIVE paired with the previous object's key. Best-effort: the reader
     * is a hint consumer, not a synchronization point.
     */
    h->handoff_magic = key;
    h->handoff = (uint8_t)(SCHED_HINT_HANDOFF_ACTIVE | flags);
    return t;
}

static inline struct sched_tag_handoff
sched_tag_handoff_begin(const void *handoff)
{
    return __sched_tag_handoff_begin_key(sched_tag_key_ptr(handoff), 0);
}

static inline struct sched_tag_handoff
sched_tag_handoff_begin_id(uint64_t id)
{
    return __sched_tag_handoff_begin_key(id, SCHED_HINT_HANDOFF_GLOBAL);
}

static inline void sched_tag_handoff_end(struct sched_tag_handoff *t)
{
    struct sched_hint *h;

    if (!t)
        return;
    h = __sched_hint_slot();
    if (!h)
        return;

    /*
     * Clear/restore the state before touching the key for the same reason.
     */
    h->handoff = t->state;
    h->handoff_magic = t->magic;
    t->magic = 0;
    t->state = 0;
}

/* ------------------------------------------------------------------------- */
/* Readers                                                                    */
/* ------------------------------------------------------------------------- */

/*
 * Reader: the value currently stored in this thread's tag payload field, or
 * 0 when the mechanism is unavailable (kernel without sched_hint support, or
 * ABI mismatch). 0 means "no tag active", so an unsupported kernel reads as
 * "nothing set" rather than an error. This is the inverse of
 * sched_tag_set(type, value).
 *
 * Note it returns only the state byte, never the magic word: the raw magic is
 * an opaque identity key that callers should not reason about. To probe it,
 * use sched_tag_test_magic() / sched_tag_test_key() below.
 */
static inline uint8_t sched_tag_get(sched_tag_type_t type) {
    struct sched_hint *hint = __sched_hint_slot();
    if (!hint)
        return 0;
    switch (type) {
        case COMPUTE_DENSE: return hint->compute_dense;
        case MEMORY_DENSE:  return hint->memory_dense;
        case ATOMIC_DENSE:  return hint->atomic_dense;
        case UNSHARED:      return hint->unshared;
        case HANDOFF:       return hint->handoff;
    }
    return 0;
}

/*
 * Exact-key probe. Keys are compared for equality:
 *   unshared / handoff : stored key equals the key of this object
 *   atomic         : stored set hash equals the hash of a one-element set
 *                    containing this object
 *
 * For a multi-variable atomic set, compare against the exact expected set
 * hash with sched_tag_test_key() rather than probing one member.
 */
static inline bool sched_tag_test_key(sched_tag_type_t type, uint64_t key) {
    struct sched_hint *hint = __sched_hint_slot();
    uint64_t stored;

    if (!hint || !key)
        return false;
    switch (type) {
        case ATOMIC_DENSE: stored = hint->atomic_magic; break;
        case UNSHARED:     stored = hint->unshared_magic; break;
        case HANDOFF:      stored = hint->handoff_magic; break;
        default:           return false;
    }
    return stored == key;
}

static inline bool sched_tag_test_magic(sched_tag_type_t type, const void *ptr) {
    return sched_tag_test_key(type, sched_tag_key_ptr(ptr));
}

static inline bool sched_tag_test_magic_id(sched_tag_type_t type, uint64_t id) {
    return sched_tag_test_key(type, id);
}

/* ------------------------------------------------------------------------- */
/* Compatibility setter                                                       */
/*                                                                            */
/* sched_tag_set() is kept for source compatibility, but each tag keeps its    */
/* own exact-key semantics:                                                    */
/*   unshared / handoff : overwrite the current exact key                     */
/*   atomic             : set the exact one-element set hash (use             */
/*                        sched_tag_atomic_add() for multi-variable sets,     */
/*                        or sched_tag_atomic_begin()/end())                  */
/*   memory             : 3-arg pointer = local single page,                  */
/*                        3-arg id      = local static identity               */
/*   global             : 3-arg integer id; *_begin_id() for scoped global    */
/*                                                                            */
/* It returns true if the write was applied; false if the mechanism is        */
/* unavailable or the type/key combination is invalid.                       */
/* ------------------------------------------------------------------------- */

static inline struct sched_hint *
__sched_tag_set_base_hint(sched_tag_type_t type, uint8_t value) {
    struct sched_hint *hint = __sched_hint_slot();
    if (!hint)
        return NULL;
    switch (type) {
        case COMPUTE_DENSE: hint->compute_dense = value; break;
        case MEMORY_DENSE:  hint->memory_dense  = value & (SCHED_HINT_MEMORY_READ_MOSTLY |
                                                           SCHED_HINT_MEMORY_WRITE_HEAVY);
                            hint->memory_magic = 0; break;
        case ATOMIC_DENSE:  hint->atomic_dense  = value & SCHED_HINT_ATOMIC_DENSE;
                            hint->atomic_magic = 0; break;
        case UNSHARED:      hint->unshared      = value & SCHED_HINT_UNSHARED_HELD;
                            hint->unshared_magic = 0; break;
        case HANDOFF:       hint->handoff      = value & SCHED_HINT_HANDOFF_ACTIVE;
                             hint->handoff_magic = 0; break;
    }
    return hint;
}

static inline bool __sched_tag_set_base(sched_tag_type_t type, uint8_t value) {
    return __sched_tag_set_base_hint(type, value) != NULL;
}

/* Setter for pointer-based local exact-key calculation */
static inline bool __sched_tag_set_ptr(sched_tag_type_t type, uint8_t value, const void *ptr) {
    struct sched_hint *hint;
    uint64_t key;

    if (type == COMPUTE_DENSE)
        return false;
    hint = __sched_tag_set_base_hint(type, value);
    if (!hint)
        return false;
    if (!value)
        return true; /* state and magic were cleared together */
    key = sched_tag_key_ptr(ptr);
    switch (type) {
        case ATOMIC_DENSE: hint->atomic_magic = key; break;
        case UNSHARED:     hint->unshared_magic = key; break;
        case HANDOFF:     hint->handoff_magic = hint->handoff ? key : 0; break;
        case MEMORY_DENSE: hint->memory_magic = __sched_tag_memory_page_key(ptr); break;
        default: break;
    }
    return true;
}

/* Setter for a ready 64-bit global key */
static inline bool __sched_tag_set_id(sched_tag_type_t type, uint8_t value, uint64_t id) {
    struct sched_hint *hint;

    if (type == COMPUTE_DENSE)
        return false;
    hint = __sched_tag_set_base_hint(type, value);
    if (!hint)
        return false;
    if (!value)
        return true;
    switch (type) {
        case MEMORY_DENSE:
            if (hint->memory_dense & (SCHED_HINT_MEMORY_READ_MOSTLY |
                                      SCHED_HINT_MEMORY_WRITE_HEAVY)) {
                hint->memory_dense |= SCHED_HINT_MEMORY_GLOBAL;
                hint->memory_magic = id;
            }
            break;
        case ATOMIC_DENSE:
            if (hint->atomic_dense & SCHED_HINT_ATOMIC_DENSE) {
                hint->atomic_dense |= SCHED_HINT_ATOMIC_GLOBAL;
                hint->atomic_magic = id;
            }
            break;
        case UNSHARED:
            if (hint->unshared & SCHED_HINT_UNSHARED_HELD) {
                hint->unshared |= SCHED_HINT_UNSHARED_GLOBAL;
                hint->unshared_magic = id;
            }
            break;
        case HANDOFF:
            if (hint->handoff & SCHED_HINT_HANDOFF_ACTIVE) {
                hint->handoff |= SCHED_HINT_HANDOFF_GLOBAL;
                hint->handoff_magic = id;
            }
            break;
        default:
            break;
    }
    return true;
}

#ifdef __cplusplus
} /* extern "C" */

/* C++ Overloads */
static inline bool sched_tag_set(sched_tag_type_t type, uint8_t value) {
    return __sched_tag_set_base(type, value);
}

static inline bool sched_tag_set(sched_tag_type_t type, uint8_t value, const void *ptr) {
    return __sched_tag_set_ptr(type, value, ptr);
}

static inline bool sched_tag_set(sched_tag_type_t type, uint8_t value, uint64_t id) {
    return __sched_tag_set_id(type, value, id);
}

#else /* __cplusplus */

/* C macros with _Generic for C11 (allows static identity ids vs pointers) */
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define __sched_tag_3(type, value, magic) _Generic((magic), \
    int: __sched_tag_set_id, \
    long: __sched_tag_set_id, \
    long long: __sched_tag_set_id, \
    unsigned int: __sched_tag_set_id, \
    unsigned long: __sched_tag_set_id, \
    unsigned long long: __sched_tag_set_id, \
    default: __sched_tag_set_ptr \
)(type, value, magic)
#else
/* Fallback for pre-C11: assume magic is a pointer, unless manually cast. */
#define __sched_tag_3(type, value, magic) __sched_tag_set_ptr(type, value, (const void*)(uintptr_t)(magic))
#endif

/* Macro dispatcher for optional 3rd argument */
#define __SCHED_TAG_MACRO(_1, _2, _3, NAME, ...) NAME
#define sched_tag_set(...) \
    __SCHED_TAG_MACRO(__VA_ARGS__, __sched_tag_3, __sched_tag_set_base)(__VA_ARGS__)

#endif /* __cplusplus */

#endif /* SCHED_TAG_H */
