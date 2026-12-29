/*===-- sched_tag.h - Source-level Scheduling Instrumentation -------------===*\
|*                                                                            *|
|* This header provides the userspace tag API over the sched_hint ABI.        *|
|*                                                                            *|
|* Data model: each thread's tags live in a 64-byte slot inside kernel-owned  *|
|* pages. The first use on a thread registers it via                          *|
|* prctl(PR_SET_SCHED_HINT, &word) and caches the backfilled slot address in  *|
|* TLS. The kernel stamps the slot header; this side only writes payloads.    *|
|*                                                                            *|
|* Tag semantics:                                                             *|
|*  unshared/atomic/handoff magic words are exact 64-bit identity keys        *|
|*  memory magic words are locality keys (local sketch + global identity)     *|
|*  unshared      current lock                                               *|
|*  atomic_dense exact atomic-variable set hash                              *|
|*  memory        hot-page locality + read/write mode                        *|
|*  handoff       current synchronous handoff object                         *|
|*                                                                            *|
|* API shape:                                                                 *|
|*   - Setters write one tag directly and it stays active until cleared or   *|
|*     overwritten.  No begin/end is needed for a plain non-nested set:      *|
|*       sched_tag_handoff_set(&q);                                          *|
|*   - A scope adds automatic restore for nested or multi-tag regions:       *|
|*       struct sched_tag_scope s = sched_tag_begin();                       *|
|*       sched_tag_handoff_set(&q);                                          *|
|*       sched_tag_memory_set(buf, SCHED_TAG_MEMORY_WRITE_HEAVY);           *|
|*       sched_tag_end(&s);                                                  *|
|*   - Adders extend a set after its seed setter:                            *|
|*       sched_tag_atomic_set(&a);                                           *|
|*       sched_tag_atomic_add(&b);                                           *|
|*   - Readers: sched_tag_get(), sched_tag_test_key[_id](), ...              *|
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
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Tag types corresponding to sched_hint fields. */
typedef enum {
    COMPUTE_DENSE,
    MEMORY_DENSE,
    ATOMIC_DENSE,
    UNSHARED,
    HANDOFF
} sched_tag_type_t;

/*
 * Userspace-facing state bits.  Values are aliases for the UAPI
 * SCHED_HINT_* bits so the ABI stays defined in sched_hint.h while the
 * public sched_tag API consistently uses SCHED_TAG_* names.
 */
enum {
    SCHED_TAG_COMPUTE_NONE  = SCHED_HINT_COMPUTE_NONE,
    SCHED_TAG_COMPUTE_INT   = SCHED_HINT_COMPUTE_INT,
    SCHED_TAG_COMPUTE_FLOAT = SCHED_HINT_COMPUTE_FLOAT,
    SCHED_TAG_COMPUTE_SIMD  = SCHED_HINT_COMPUTE_SIMD,
    SCHED_TAG_COMPUTE_CTRL  = SCHED_HINT_COMPUTE_CTRL,

    SCHED_TAG_MEMORY_NONE        = SCHED_HINT_MEMORY_NONE,
    SCHED_TAG_MEMORY_READ_MOSTLY = SCHED_HINT_MEMORY_READ_MOSTLY,
    SCHED_TAG_MEMORY_WRITE_HEAVY = SCHED_HINT_MEMORY_WRITE_HEAVY,
    SCHED_TAG_MEMORY_GLOBAL      = SCHED_HINT_MEMORY_GLOBAL,

    SCHED_TAG_ATOMIC_NONE   = SCHED_HINT_ATOMIC_NONE,
    SCHED_TAG_ATOMIC_DENSE  = SCHED_HINT_ATOMIC_DENSE,
    SCHED_TAG_ATOMIC_GLOBAL = SCHED_HINT_ATOMIC_GLOBAL,

    SCHED_TAG_UNSHARED_NONE   = SCHED_HINT_UNSHARED_NONE,
    SCHED_TAG_UNSHARED_HELD   = SCHED_HINT_UNSHARED_HELD,
    SCHED_TAG_UNSHARED_WAIT   = SCHED_HINT_UNSHARED_WAIT,
    SCHED_TAG_UNSHARED_GLOBAL = SCHED_HINT_UNSHARED_GLOBAL,

    SCHED_TAG_HANDOFF_NONE   = SCHED_HINT_HANDOFF_NONE,
    SCHED_TAG_HANDOFF_ACTIVE = SCHED_HINT_HANDOFF_ACTIVE,
    SCHED_TAG_HANDOFF_GLOBAL = SCHED_HINT_HANDOFF_GLOBAL,
};

/*
 * Typed tag masks.
 *
 * These are uint8_t aliases so they remain ABI-compatible with the slot
 * payload and accept bitwise-OR expressions in both C and C++.  The valid
 * bits for each mask are:
 *
 *   sched_tag_compute_mask_t:
 *       SCHED_TAG_COMPUTE_INT | FLOAT | SIMD | CTRL
 *   sched_tag_memory_mode_t:
 *       exactly one of SCHED_TAG_MEMORY_READ_MOSTLY / WRITE_HEAVY
 *       (GLOBAL is added internally by the _id setters)
 *   sched_tag_unshared_role_t:
 *       exactly one of SCHED_TAG_UNSHARED_HELD / WAIT
 *       (GLOBAL is added internally by the _id setters)
 *
 * Passing 0 clears the tag; unknown bits and invalid combinations are
 * rejected by the setters without touching the slot.
 */
typedef uint8_t sched_tag_compute_mask_t;
typedef uint8_t sched_tag_memory_mode_t;
typedef uint8_t sched_tag_unshared_role_t;

#define SCHED_TAG_COMPUTE_MASK_ALL \
    (SCHED_TAG_COMPUTE_INT | SCHED_TAG_COMPUTE_FLOAT | \
     SCHED_TAG_COMPUTE_SIMD | SCHED_TAG_COMPUTE_CTRL)
#define SCHED_TAG_MEMORY_MODE_ALL \
    (SCHED_TAG_MEMORY_READ_MOSTLY | SCHED_TAG_MEMORY_WRITE_HEAVY)
#define SCHED_TAG_UNSHARED_ROLE_ALL \
    (SCHED_TAG_UNSHARED_HELD | SCHED_TAG_UNSHARED_WAIT)

/*
 * Per-thread slot cache, defined once in the library (libsched_tag).
 * Shared by every translation unit, so all writers and readers hit the same
 * cell for the current thread.
 *
 * NULL                   — not yet registered (first use registers)
 * __SCHED_TAG_DISABLED  — registration failed; give up for this thread
 * otherwise              — this thread's live slot
 */
extern __thread struct sched_hint *__sched_hint_ptr
    __attribute__((tls_model("initial-exec")));

/* Cache value for "registration failed, stop trying". Real slots are 64-byte
 * aligned userspace addresses, so 1 can never be one. */
#define __SCHED_TAG_DISABLED ((struct sched_hint *)1)

/*
 * Register the calling thread and return its slot, or NULL on failure.
 * Defined once in the library (libsched_tag). Idempotent kernel-side,
 * but we call it at most once per thread: on failure the cache settles on the
 * disabled sentinel — permanent for this thread, since retrying would only win
 * back a rare ENOMEM and would cost a failed prctl per tag write on kernels
 * without support.
 */
extern struct sched_hint *__sched_hint_register(void);

static inline struct sched_hint *__sched_hint_slot(void)
{
    struct sched_hint *h = __sched_hint_ptr;

    if ((uintptr_t)h <= 1)
        return h ? NULL : __sched_hint_register();
    return h;
}

/*
 * Process-wide salt for pointer identity keys. Every thread shares it, so the
 * same lock address maps to the same key inside one process.
 */
extern uint64_t __sched_tag_process_salt;

/*
 * Exact identity keys.
 *
 *   pointer key : hash64(ptr ^ per-process salt)
 *   static key  : hash64(id), or sched_tag_global_id(dev, ino)
 *
 * A null pointer / zero id maps to 0, which means "no key / no info".
 */
#define SCHED_TAG_HASH_MULT 0x9E3779B97F4A7C15ULL

static inline uint64_t sched_tag_hash64(uint64_t x)
{
    x *= SCHED_TAG_HASH_MULT;
    x ^= x >> 32;
    return x;
}

static inline uint64_t sched_tag_key_ptr(const void *ptr)
{
    if (!ptr)
        return 0;
    return sched_tag_hash64((uint64_t)(uintptr_t)ptr ^
                            __sched_tag_process_salt);
}

static inline uint64_t sched_tag_key_id(uint64_t id)
{
    return id ? sched_tag_hash64(id) : 0;
}

static inline uint64_t sched_tag_global_id(uint64_t dev, uint64_t ino)
{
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
/* Scope: snapshot/restore the whole tag payload                             */
/*                                                                           */
/* begin() only snapshots; it does not set any tag.  end() restores the      */
/* snapshot, so an inner scope automatically returns to the outer state.     */
/* Setters used without a scope simply persist until cleared or overwritten. */
/* ------------------------------------------------------------------------- */

#define __SCHED_TAG_PAYLOAD_OFFSET offsetof(struct sched_hint, compute_dense)
#define __SCHED_TAG_PAYLOAD_SIZE \
    (sizeof(struct sched_hint) - __SCHED_TAG_PAYLOAD_OFFSET)

struct sched_tag_scope {
    uint8_t payload[__SCHED_TAG_PAYLOAD_SIZE];
};

static inline struct sched_tag_scope sched_tag_begin(void)
{
    struct sched_tag_scope s = {{0}};
    struct sched_hint *h = __sched_hint_slot();

    if (h)
        memcpy(s.payload,
               (const uint8_t *)h + __SCHED_TAG_PAYLOAD_OFFSET,
               sizeof(s.payload));
    return s;
}

static inline void sched_tag_end(struct sched_tag_scope *s)
{
    struct sched_hint *h;

    if (!s)
        return;
    h = __sched_hint_slot();
    if (!h)
        return;
    memcpy((uint8_t *)h + __SCHED_TAG_PAYLOAD_OFFSET, s->payload,
           sizeof(s->payload));
}

/*
 * Publish a state/magic pair with the ordering that keeps the kernel from
 * seeing ACTIVE paired with the previous object's key.  The slot is a hint,
 * so this is best-effort, not atomic.
 */
static inline bool __sched_tag_publish(uint8_t *state, __u64 *magic,
                                       uint8_t new_state, uint64_t key)
{
    if (!new_state) {
        *state = 0;
        *magic = 0;
    } else {
        *magic = key;
        *state = new_state;
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* Setters                                                                    */
/* ------------------------------------------------------------------------- */

static inline bool __sched_tag_compute_mask_valid(sched_tag_compute_mask_t mask)
{
    return !(mask & (uint8_t)~SCHED_TAG_COMPUTE_MASK_ALL);
}

static inline bool sched_tag_compute_set(sched_tag_compute_mask_t mask)
{
    struct sched_hint *h;

    if (!__sched_tag_compute_mask_valid(mask))
        return false;
    h = __sched_hint_slot();
    if (!h)
        return false;
    h->compute_dense = mask;
    return true;
}

/*
 * unshared has two exclusive roles: HELD and WAIT.  NONE clears the tag.
 * HELD | WAIT and unknown bits are rejected without touching the slot.
 */
static inline bool __sched_tag_unshared_role_valid(
    sched_tag_unshared_role_t role)
{
    if (role & (uint8_t)~SCHED_TAG_UNSHARED_ROLE_ALL)
        return false;
    if ((role & SCHED_TAG_UNSHARED_HELD) &&
        (role & SCHED_TAG_UNSHARED_WAIT))
        return false;
    return true;
}

static inline bool sched_tag_unshared_set(const void *lock,
                                          sched_tag_unshared_role_t role)
{
    struct sched_hint *h;

    if (!__sched_tag_unshared_role_valid(role))
        return false;
    h = __sched_hint_slot();
    if (!h)
        return false;
    if (!role)
        return __sched_tag_publish(&h->unshared, &h->unshared_magic, 0, 0);
    return __sched_tag_publish(&h->unshared, &h->unshared_magic, role,
                               sched_tag_key_ptr(lock));
}

static inline bool sched_tag_unshared_set_id(uint64_t id,
                                              sched_tag_unshared_role_t role)
{
    struct sched_hint *h;

    if (!__sched_tag_unshared_role_valid(role))
        return false;
    h = __sched_hint_slot();
    if (!h)
        return false;
    if (!role)
        return __sched_tag_publish(&h->unshared, &h->unshared_magic, 0, 0);
    return __sched_tag_publish(&h->unshared, &h->unshared_magic,
                               role | SCHED_TAG_UNSHARED_GLOBAL, id);
}

static inline bool sched_tag_atomic_set(const void *var)
{
    struct sched_hint *h = __sched_hint_slot();

    if (!h)
        return false;
    return __sched_tag_publish(&h->atomic_dense, &h->atomic_magic,
                               SCHED_TAG_ATOMIC_DENSE,
                               sched_tag_key_ptr(var));
}

static inline bool sched_tag_atomic_set_id(uint64_t id)
{
    struct sched_hint *h = __sched_hint_slot();

    if (!h)
        return false;
    return __sched_tag_publish(&h->atomic_dense, &h->atomic_magic,
                               SCHED_TAG_ATOMIC_DENSE |
                                   SCHED_TAG_ATOMIC_GLOBAL,
                               id);
}

static inline bool __sched_tag_memory_mode_valid(
    sched_tag_memory_mode_t mode)
{
    if (mode & (uint8_t)~SCHED_TAG_MEMORY_MODE_ALL)
        return false;
    if ((mode & SCHED_TAG_MEMORY_READ_MOSTLY) &&
        (mode & SCHED_TAG_MEMORY_WRITE_HEAVY))
        return false;
    return true;
}

static inline bool sched_tag_memory_set(const void *page,
                                        sched_tag_memory_mode_t mode)
{
    struct sched_hint *h;

    if (!__sched_tag_memory_mode_valid(mode))
        return false;
    h = __sched_hint_slot();
    if (!h)
        return false;
    return __sched_tag_publish(&h->memory_dense, &h->memory_magic, mode,
                               mode ? __sched_tag_memory_page_key(page) : 0);
}

static inline bool sched_tag_memory_set_id(uint64_t id,
                                            sched_tag_memory_mode_t mode)
{
    struct sched_hint *h;

    if (!__sched_tag_memory_mode_valid(mode))
        return false;
    h = __sched_hint_slot();
    if (!h)
        return false;
    return __sched_tag_publish(&h->memory_dense, &h->memory_magic,
                               mode ? (mode | SCHED_TAG_MEMORY_GLOBAL) : 0,
                               mode ? id : 0);
}

static inline bool sched_tag_handoff_set(const void *obj)
{
    struct sched_hint *h = __sched_hint_slot();

    if (!h)
        return false;
    return __sched_tag_publish(&h->handoff, &h->handoff_magic,
                               SCHED_TAG_HANDOFF_ACTIVE,
                               sched_tag_key_ptr(obj));
}

static inline bool sched_tag_handoff_set_id(uint64_t id)
{
    struct sched_hint *h = __sched_hint_slot();

    if (!h)
        return false;
    return __sched_tag_publish(&h->handoff, &h->handoff_magic,
                               SCHED_TAG_HANDOFF_ACTIVE |
                                   SCHED_TAG_HANDOFF_GLOBAL,
                               id);
}

/* ------------------------------------------------------------------------- */
/* Adders: extend an atomic/memory set after its seed setter                  */
/* ------------------------------------------------------------------------- */

static inline bool sched_tag_atomic_add_key(uint64_t key)
{
    struct sched_hint *h = __sched_hint_slot();

    if (!h || !key)
        return false;
    if (!(h->atomic_dense & SCHED_TAG_ATOMIC_DENSE))
        return false;
    if (h->atomic_dense & SCHED_TAG_ATOMIC_GLOBAL)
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
    if (!(h->atomic_dense & SCHED_TAG_ATOMIC_DENSE))
        return false;
    if (!(h->atomic_dense & SCHED_TAG_ATOMIC_GLOBAL))
        return false;
    h->atomic_magic ^= id;
    return true;
}

static inline bool sched_tag_memory_add(const void *addr)
{
    struct sched_hint *h = __sched_hint_slot();
    uint64_t key;

    if (!h || !addr)
        return false;
    if (!(h->memory_dense & (SCHED_TAG_MEMORY_READ_MOSTLY |
                             SCHED_TAG_MEMORY_WRITE_HEAVY)))
        return false;
    if (h->memory_dense & SCHED_TAG_MEMORY_GLOBAL)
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
    if (!(h->memory_dense & (SCHED_TAG_MEMORY_READ_MOSTLY |
                             SCHED_TAG_MEMORY_WRITE_HEAVY)))
        return false;
    if (!(h->memory_dense & SCHED_TAG_MEMORY_GLOBAL))
        return false;
    h->memory_magic ^= id;
    return true;
}

/* ------------------------------------------------------------------------- */
/* Clearers                                                                   */
/* ------------------------------------------------------------------------- */

static inline bool sched_tag_atomic_clear(void)
{
    struct sched_hint *h = __sched_hint_slot();
    bool had_data;

    if (!h)
        return false;
    had_data = h->atomic_dense != SCHED_TAG_ATOMIC_NONE ||
               h->atomic_magic != 0;
    h->atomic_dense = SCHED_TAG_ATOMIC_NONE;
    h->atomic_magic = 0;
    return had_data;
}

static inline bool sched_tag_memory_clear(void)
{
    struct sched_hint *h = __sched_hint_slot();
    bool had_data;

    if (!h)
        return false;
    had_data = h->memory_dense != SCHED_TAG_MEMORY_NONE ||
               h->memory_magic != 0;
    h->memory_dense = SCHED_TAG_MEMORY_NONE;
    h->memory_magic = 0;
    return had_data;
}

static inline bool sched_tag_unshared_clear(void)
{
    struct sched_hint *h = __sched_hint_slot();

    if (!h)
        return false;
    return __sched_tag_publish(&h->unshared, &h->unshared_magic, 0, 0);
}

static inline bool sched_tag_handoff_clear(void)
{
    struct sched_hint *h = __sched_hint_slot();

    if (!h)
        return false;
    return __sched_tag_publish(&h->handoff, &h->handoff_magic, 0, 0);
}

static inline void sched_tag_clear_all(void)
{
    struct sched_hint *h = __sched_hint_slot();

    if (!h)
        return;
    h->compute_dense = 0;
    __sched_tag_publish(&h->memory_dense, &h->memory_magic, 0, 0);
    __sched_tag_publish(&h->atomic_dense, &h->atomic_magic, 0, 0);
    __sched_tag_publish(&h->unshared, &h->unshared_magic, 0, 0);
    __sched_tag_publish(&h->handoff, &h->handoff_magic, 0, 0);
}

/* ------------------------------------------------------------------------- */
/* Readers                                                                    */
/* ------------------------------------------------------------------------- */

/*
 * Reader: the value currently stored in this thread's tag payload field, or
 * 0 when the mechanism is unavailable (kernel without sched_hint support, or
 * ABI mismatch). 0 means "no tag active", so an unsupported kernel reads as
 * "nothing set" rather than an error.
 */
static inline uint8_t sched_tag_get(sched_tag_type_t type)
{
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
static inline bool sched_tag_test_key(sched_tag_type_t type, uint64_t key)
{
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

static inline bool sched_tag_test_magic(sched_tag_type_t type, const void *ptr)
{
    return sched_tag_test_key(type, sched_tag_key_ptr(ptr));
}

static inline bool sched_tag_test_magic_id(sched_tag_type_t type, uint64_t id)
{
    return sched_tag_test_key(type, id);
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* SCHED_TAG_H */
