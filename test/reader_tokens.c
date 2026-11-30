/*
 * test/reader_tokens.c — Userspace-only unit test for the token API.
 *
 * The kernel slot is faked here, so this test runs on any host and checks the
 * pure C logic: nesting, exact keys, atomic/memory set hashes, handoff,
 * key-first begin signatures, add/clear results, and the compatibility
 * sched_tag_set() wrappers.
 *
 * Build & run (no libsched_tag needed):
 *   cc -std=c11 -I include -I <kernel>/usr/include \
 *      test/reader_tokens.c -o /tmp/test_tokens
 *   /tmp/test_tokens
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "../include/sched_tag.h"

/* Provide the library-side symbols locally so we can use a fake slot. */
__thread struct sched_hint *__sched_hint_ptr;
uint64_t __sched_tag_process_salt = 0x123456789ABCDEF0ULL;

struct sched_hint *__sched_hint_register(void)
{
    return __sched_hint_ptr;
}

static struct sched_hint fake_slot;
static int failures;

static void check_u8(const char *what, uint8_t expect, uint8_t actual)
{
    if (expect != actual) {
        printf("FAIL %-42s expected %u, got %u\n", what, expect, actual);
        failures++;
    } else {
        printf("ok   %-42s %u\n", what, actual);
    }
}

static void check_key(const char *what, uint64_t expect, uint64_t actual)
{
    if (expect != actual) {
        printf("FAIL %-42s expected 0x%016llx, got 0x%016llx\n", what,
               (unsigned long long)expect, (unsigned long long)actual);
        failures++;
    } else {
        printf("ok   %-42s 0x%016llx\n", what,
               (unsigned long long)actual);
    }
}

static void reset_slot(void)
{
    memset(&fake_slot, 0, sizeof(fake_slot));
}

int main(void)
{
    int lock_a = 0, lock_b = 0, atomic_a = 0, atomic_b = 0;
    int handoff_q1 = 0, handoff_q2 = 0;
    uint64_t key_a = sched_tag_key_ptr(&lock_a);
    uint64_t key_b = sched_tag_key_ptr(&lock_b);
    uint64_t ka = sched_tag_key_ptr(&atomic_a);
    uint64_t kb = sched_tag_key_ptr(&atomic_b);
    uint64_t q1 = sched_tag_key_ptr(&handoff_q1);
    uint64_t q2 = sched_tag_key_ptr(&handoff_q2);

    __sched_hint_ptr = &fake_slot;

    printf("=== token API unit test ===\n");

    /* --- unshared: overwrite + nested restore --- */
    reset_slot();
    {
        struct sched_tag_unshared outer = sched_tag_unshared_begin(&lock_a);
        check_u8("unshared outer state", SCHED_HINT_UNSHARED_HELD,
                 fake_slot.unshared);
        check_key("unshared outer key", key_a, fake_slot.unshared_magic);

        struct sched_tag_unshared inner = sched_tag_unshared_begin(&lock_b);
        check_key("unshared inner key", key_b, fake_slot.unshared_magic);

        sched_tag_unshared_end(&inner);
        check_key("unshared inner leave restores outer", key_a,
                  fake_slot.unshared_magic);

        sched_tag_unshared_end(&outer);
        check_u8("unshared outer leave state", SCHED_HINT_UNSHARED_NONE,
                 fake_slot.unshared);
        check_key("unshared outer leave key", 0, fake_slot.unshared_magic);
    }

    /* --- unshared: static id variant --- */
    reset_slot();
    {
        struct sched_tag_unshared t = sched_tag_unshared_begin_id(0xDEADBEEFULL);
        check_u8("unshared _id state",
                 SCHED_HINT_UNSHARED_HELD | SCHED_HINT_UNSHARED_GLOBAL,
                 fake_slot.unshared);
        check_key("unshared _id key", 0xDEADBEEFULL,
                  fake_slot.unshared_magic);
        sched_tag_unshared_end(&t);
    }

    /* --- compute: overwrite + nested restore --- */
    reset_slot();
    {
        struct sched_tag_compute outer =
            sched_tag_compute_begin(SCHED_HINT_COMPUTE_INT);
        check_u8("compute outer state", SCHED_HINT_COMPUTE_INT,
                 fake_slot.compute_dense);

        struct sched_tag_compute inner =
            sched_tag_compute_begin(SCHED_HINT_COMPUTE_INT | SCHED_HINT_COMPUTE_SIMD);
        check_u8("compute inner state",
                 SCHED_HINT_COMPUTE_INT | SCHED_HINT_COMPUTE_SIMD,
                 fake_slot.compute_dense);

        sched_tag_compute_end(&inner);
        check_u8("compute leave restores outer", SCHED_HINT_COMPUTE_INT,
                 fake_slot.compute_dense);

        sched_tag_compute_end(&outer);
        check_u8("compute outer leave state", SCHED_HINT_COMPUTE_NONE,
                 fake_slot.compute_dense);
    }

    /* --- atomic: exact set hash, order independent, restore --- */
    reset_slot();
    {
        struct sched_tag_atomic t = sched_tag_atomic_begin(&atomic_a);
        check_u8("atomic add b applied", 1,
                 sched_tag_atomic_add(&atomic_b));
        check_u8("atomic set state", SCHED_HINT_ATOMIC_DENSE,
                 fake_slot.atomic_dense);
        check_key("atomic set hash a^b", ka ^ kb, fake_slot.atomic_magic);
        check_u8("atomic exact set probe", 1,
                 sched_tag_test_key(ATOMIC_DENSE, ka ^ kb));
        check_u8("atomic single-member probe is false", 0,
                 sched_tag_test_magic(ATOMIC_DENSE, &atomic_a));
        sched_tag_atomic_end(&t);
        check_u8("atomic leave state", SCHED_HINT_ATOMIC_NONE,
                 fake_slot.atomic_dense);
        check_key("atomic leave magic", 0, fake_slot.atomic_magic);
    }

    /* --- atomic: empty seed, add without active tag, clear result --- */
    reset_slot();
    {
        check_u8("atomic add without enter rejected", 0,
                 sched_tag_atomic_add(&atomic_a));
        check_key("atomic add without enter keeps magic", 0,
                  fake_slot.atomic_magic);

        struct sched_tag_atomic t = sched_tag_atomic_begin(NULL);
        check_u8("atomic NULL seed active", SCHED_HINT_ATOMIC_DENSE,
                 fake_slot.atomic_dense);
        check_key("atomic NULL seed empty magic", 0, fake_slot.atomic_magic);
        check_u8("atomic add after NULL seed applied", 1,
                 sched_tag_atomic_add(&atomic_a));
        check_key("atomic NULL seed + a", ka, fake_slot.atomic_magic);
        check_u8("atomic clear reports data", 1, sched_tag_atomic_clear());
        check_u8("atomic second clear reports nothing", 0,
                 sched_tag_atomic_clear());
        sched_tag_atomic_end(&t);
    }

    /* --- atomic: partial overlap is a different exact key --- */
    reset_slot();
    {
        struct sched_tag_atomic t = sched_tag_atomic_begin(&atomic_a);
        check_key("atomic {a} hash", ka, fake_slot.atomic_magic);
        check_u8("atomic {a} != {a,b}", 1, ka != (ka ^ kb));
        check_u8("atomic clear reports data", 1, sched_tag_atomic_clear());
        check_u8("atomic clear state", SCHED_HINT_ATOMIC_NONE,
                 fake_slot.atomic_dense);
        check_key("atomic clear magic", 0, fake_slot.atomic_magic);
        sched_tag_atomic_end(&t);
    }

    /* --- handoff: synchronous handoff object, begin/end --- */
    reset_slot();
    {
        struct sched_tag_handoff h = sched_tag_handoff_begin(&handoff_q1);
        check_u8("handoff state", SCHED_HINT_HANDOFF_ACTIVE,
                 fake_slot.handoff);
        check_key("handoff magic", q1, fake_slot.handoff_magic);

        sched_tag_handoff_end(&h);
        check_u8("handoff end state", SCHED_HINT_HANDOFF_NONE,
                 fake_slot.handoff);
        check_key("handoff end magic", 0, fake_slot.handoff_magic);
    }

    reset_slot();
    {
        struct sched_tag_handoff outer = sched_tag_handoff_begin(&handoff_q1);
        struct sched_tag_handoff inner = sched_tag_handoff_begin(&handoff_q2);

        check_u8("handoff inner state", SCHED_HINT_HANDOFF_ACTIVE,
                 fake_slot.handoff);
        check_key("handoff inner magic", q2, fake_slot.handoff_magic);

        sched_tag_handoff_end(&inner);
        check_u8("handoff restore state", SCHED_HINT_HANDOFF_ACTIVE,
                 fake_slot.handoff);
        check_key("handoff restore magic", q1, fake_slot.handoff_magic);

        sched_tag_handoff_end(&outer);
        check_u8("handoff outer end state", SCHED_HINT_HANDOFF_NONE,
                 fake_slot.handoff);
        check_key("handoff outer end magic", 0, fake_slot.handoff_magic);
    }

    reset_slot();
    {
        struct sched_tag_handoff t = sched_tag_handoff_begin_id(0xCAFEBABEULL);
        check_u8("handoff _id state",
                 SCHED_HINT_HANDOFF_ACTIVE | SCHED_HINT_HANDOFF_GLOBAL,
                 fake_slot.handoff);
        check_key("handoff _id magic", 0xCAFEBABEULL,
                  fake_slot.handoff_magic);
        sched_tag_handoff_end(&t);
    }

    reset_slot();
    {
        struct sched_tag_handoff t = sched_tag_handoff_begin(NULL);
        check_u8("handoff NULL state", SCHED_HINT_HANDOFF_ACTIVE,
                 fake_slot.handoff);
        check_key("handoff NULL magic", 0, fake_slot.handoff_magic);
        sched_tag_handoff_end(&t);
    }

    /* --- memory_dense: local exact set + global identity --- */
    reset_slot();
    {
        char local_a[4096] __attribute__((aligned(4096)));
        char local_b[4096] __attribute__((aligned(4096)));
        uint64_t ka = __sched_tag_memory_page_key(local_a);
        uint64_t kb = __sched_tag_memory_page_key(local_b);

        struct sched_tag_memory outer =
            sched_tag_memory_begin(local_a, SCHED_HINT_MEMORY_READ_MOSTLY);
        check_u8("memory outer state", SCHED_HINT_MEMORY_READ_MOSTLY,
                 fake_slot.memory_dense);
        check_key("memory outer seed magic", ka, fake_slot.memory_magic);

        check_u8("memory add b applied", 1,
                 sched_tag_memory_add(local_b));
        check_key("memory outer local a^b", ka ^ kb, fake_slot.memory_magic);

        struct sched_tag_memory inner =
            sched_tag_memory_begin_id(0x1111222233334444ULL,
                                      SCHED_HINT_MEMORY_WRITE_HEAVY);
        check_u8("memory inner state",
                 SCHED_HINT_MEMORY_WRITE_HEAVY | SCHED_HINT_MEMORY_GLOBAL,
                 fake_slot.memory_dense);
        check_key("memory inner global", 0x1111222233334444ULL,
                  fake_slot.memory_magic);
        check_u8("memory add global id applied", 1,
                 sched_tag_memory_add_id(0x2222333344445555ULL));
        check_key("memory inner global xor",
                  0x1111222233334444ULL ^ 0x2222333344445555ULL,
                  fake_slot.memory_magic);
        check_u8("memory global rejects local add", 0,
                 sched_tag_memory_add(local_a));
        check_key("memory global rejects local add",
                  0x1111222233334444ULL ^ 0x2222333344445555ULL,
                  fake_slot.memory_magic);

        sched_tag_memory_end(&inner);
        check_u8("memory leave restores state", SCHED_HINT_MEMORY_READ_MOSTLY,
                 fake_slot.memory_dense);
        check_key("memory leave restores magic", ka ^ kb,
                  fake_slot.memory_magic);

        sched_tag_memory_end(&outer);
        check_u8("memory outer leave state", SCHED_HINT_MEMORY_NONE,
                 fake_slot.memory_dense);
        check_key("memory outer leave magic", 0, fake_slot.memory_magic);
    }

    /* --- memory_dense: empty seed, add without active tag, clear result --- */
    reset_slot();
    {
        int local_a = 0;
        uint64_t ka = __sched_tag_memory_page_key(&local_a);

        check_u8("memory add without enter rejected", 0,
                 sched_tag_memory_add(&local_a));
        check_key("memory add without enter keeps magic", 0,
                  fake_slot.memory_magic);

        struct sched_tag_memory t =
            sched_tag_memory_begin(NULL, SCHED_HINT_MEMORY_WRITE_HEAVY);
        check_u8("memory NULL seed state", SCHED_HINT_MEMORY_WRITE_HEAVY,
                 fake_slot.memory_dense);
        check_key("memory NULL seed empty magic", 0, fake_slot.memory_magic);
        check_u8("memory add after NULL seed applied", 1,
                 sched_tag_memory_add(&local_a));
        check_key("memory NULL seed + a", ka, fake_slot.memory_magic);
        check_u8("memory clear reports data", 1, sched_tag_memory_clear());
        check_u8("memory clear state", SCHED_HINT_MEMORY_NONE,
                 fake_slot.memory_dense);
        check_key("memory clear magic", 0, fake_slot.memory_magic);
        check_u8("memory second clear reports nothing", 0,
                 sched_tag_memory_clear());
        sched_tag_memory_end(&t);
    }

    reset_slot();
    {
        int local_a = 0;
        uint64_t ka = __sched_tag_memory_page_key(&local_a);
        uint64_t g0 = 0x5555666677778888ULL;

        sched_tag_set(MEMORY_DENSE, SCHED_HINT_MEMORY_WRITE_HEAVY, &local_a);
        check_u8("memory set local state", SCHED_HINT_MEMORY_WRITE_HEAVY,
                 fake_slot.memory_dense);
        check_key("memory set local magic", ka, fake_slot.memory_magic);

        sched_tag_set(MEMORY_DENSE, SCHED_HINT_MEMORY_READ_MOSTLY, 0x1234ULL);
        check_u8("memory set id state",
                 SCHED_HINT_MEMORY_READ_MOSTLY | SCHED_HINT_MEMORY_GLOBAL,
                 fake_slot.memory_dense);
        check_key("memory set id magic", 0x1234ULL, fake_slot.memory_magic);

        sched_tag_set(MEMORY_DENSE, SCHED_HINT_MEMORY_WRITE_HEAVY, g0);
        check_u8("memory set global state",
                 SCHED_HINT_MEMORY_WRITE_HEAVY | SCHED_HINT_MEMORY_GLOBAL,
                 fake_slot.memory_dense);
        check_key("memory set global magic", g0, fake_slot.memory_magic);

        sched_tag_set(MEMORY_DENSE, SCHED_HINT_MEMORY_NONE);
        check_u8("memory clear state", SCHED_HINT_MEMORY_NONE,
                 fake_slot.memory_dense);
        check_key("memory clear magic", 0, fake_slot.memory_magic);
    }

    /* --- global entry points: atomic / unshared / dep --- */
    reset_slot();
    {
        uint64_t gid = 0x9999AAAABBBBCCCCULL;

        struct sched_tag_atomic a = sched_tag_atomic_begin_id(gid);
        check_u8("atomic global state",
                 SCHED_HINT_ATOMIC_DENSE | SCHED_HINT_ATOMIC_GLOBAL,
                 fake_slot.atomic_dense);
        check_key("atomic global magic", gid, fake_slot.atomic_magic);
        check_u8("atomic global add applied", 1,
                 sched_tag_atomic_add_id(0x1111222233334444ULL));
        check_key("atomic global xor",
                  gid ^ 0x1111222233334444ULL, fake_slot.atomic_magic);
        check_u8("atomic global rejects local add", 0,
                 sched_tag_atomic_add(&atomic_a));
        check_key("atomic global rejects local add",
                  gid ^ 0x1111222233334444ULL, fake_slot.atomic_magic);
        sched_tag_atomic_end(&a);

        struct sched_tag_unshared u = sched_tag_unshared_begin_id(gid);
        check_u8("unshared global state",
                 SCHED_HINT_UNSHARED_HELD | SCHED_HINT_UNSHARED_GLOBAL,
                 fake_slot.unshared);
        check_key("unshared global magic", gid, fake_slot.unshared_magic);
        sched_tag_unshared_end(&u);

        struct sched_tag_handoff d = sched_tag_handoff_begin_id(gid);
        check_u8("handoff global state",
                 SCHED_HINT_HANDOFF_ACTIVE | SCHED_HINT_HANDOFF_GLOBAL,
                 fake_slot.handoff);
        check_key("handoff global magic", gid, fake_slot.handoff_magic);
        sched_tag_handoff_end(&d);
    }

    /* --- sched_tag_set() for non-memory tags --- */
    reset_slot();
    {
        uint64_t gid = 0xABCDEF0123456789ULL;

        check_u8("set id atomic applied", 1,
                 sched_tag_set(ATOMIC_DENSE, SCHED_HINT_ATOMIC_DENSE, gid));
        check_u8("set id atomic state",
                 SCHED_HINT_ATOMIC_DENSE | SCHED_HINT_ATOMIC_GLOBAL,
                 fake_slot.atomic_dense);
        check_key("set id atomic magic", gid, fake_slot.atomic_magic);

        sched_tag_set(UNSHARED, SCHED_HINT_UNSHARED_HELD, gid);
        check_u8("set id unshared state",
                 SCHED_HINT_UNSHARED_HELD | SCHED_HINT_UNSHARED_GLOBAL,
                 fake_slot.unshared);
        check_key("set id unshared magic", gid,
                  fake_slot.unshared_magic);

        sched_tag_set(HANDOFF, SCHED_HINT_HANDOFF_ACTIVE, gid);
        check_u8("set id handoff state",
                 SCHED_HINT_HANDOFF_ACTIVE | SCHED_HINT_HANDOFF_GLOBAL,
                 fake_slot.handoff);
        check_key("set id handoff magic", gid, fake_slot.handoff_magic);
    }

    /* --- compatibility sched_tag_set() --- */
    reset_slot();
    {
        sched_tag_set(UNSHARED, SCHED_HINT_UNSHARED_HELD, &lock_a);
        check_u8("compat unshared state", SCHED_HINT_UNSHARED_HELD,
                 fake_slot.unshared);
        check_key("compat unshared key", key_a, fake_slot.unshared_magic);
        sched_tag_set(UNSHARED, SCHED_HINT_UNSHARED_NONE);
        check_u8("compat unshared clear state", SCHED_HINT_UNSHARED_NONE,
                 fake_slot.unshared);
        check_key("compat unshared clear key", 0, fake_slot.unshared_magic);
    }

    reset_slot();
    {
        sched_tag_set(COMPUTE_DENSE, SCHED_HINT_COMPUTE_INT);
        check_u8("compat compute state", SCHED_HINT_COMPUTE_INT,
                 fake_slot.compute_dense);
        sched_tag_set(COMPUTE_DENSE, SCHED_HINT_COMPUTE_NONE);
        check_u8("compat compute clear", SCHED_HINT_COMPUTE_NONE,
                 fake_slot.compute_dense);
    }

    reset_slot();
    {
        sched_tag_set(ATOMIC_DENSE, SCHED_HINT_ATOMIC_DENSE, &atomic_a);
        check_u8("compat atomic single state", SCHED_HINT_ATOMIC_DENSE,
                 fake_slot.atomic_dense);
        check_key("compat atomic single key", ka, fake_slot.atomic_magic);
        sched_tag_set(ATOMIC_DENSE, SCHED_HINT_ATOMIC_NONE);
        check_u8("compat atomic clear state", SCHED_HINT_ATOMIC_NONE,
                 fake_slot.atomic_dense);
        check_key("compat atomic clear key", 0, fake_slot.atomic_magic);
    }

    reset_slot();
    {
        sched_tag_set(HANDOFF, SCHED_HINT_HANDOFF_ACTIVE, &handoff_q1);
        check_u8("compat handoff state", SCHED_HINT_HANDOFF_ACTIVE,
                 fake_slot.handoff);
        check_key("compat handoff key", q1, fake_slot.handoff_magic);
        sched_tag_set(HANDOFF, SCHED_HINT_HANDOFF_NONE);
        check_u8("compat handoff clear state", SCHED_HINT_HANDOFF_NONE,
                 fake_slot.handoff);
        check_key("compat handoff clear key", 0, fake_slot.handoff_magic);
    }

    printf("\n=== %s (%d failure(s)) ===\n",
           failures == 0 ? "ALL PASSED" : "SOME FAILED", failures);
    return failures != 0;
}
