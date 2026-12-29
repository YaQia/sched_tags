/*
 * test/reader_tokens.c — Userspace-only unit test for the tag API.
 *
 * The kernel slot is faked here, so this test runs on any host and checks the
 * pure C logic: setters, adders, clearers, readers, and scope nesting.
 *
 * Build & run (no libsched_tag needed):
 *   cc -std=c11 -I include -I <kernel>/include/uapi \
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
    uint64_t gid = 0x1234567890ABCDEFULL;
    uint64_t gid2 = 0x1111222233334444ULL;
    char page_a[4096] __attribute__((aligned(4096)));
    char page_b[4096] __attribute__((aligned(4096)));
    uint64_t pa = __sched_tag_memory_page_key(page_a);
    uint64_t pb = __sched_tag_memory_page_key(page_b);

    __sched_hint_ptr = &fake_slot;

    printf("=== tag API unit test ===\n");

    /* --- compute_dense: set / overwrite / clear --- */
    reset_slot();
    sched_tag_compute_set(SCHED_TAG_COMPUTE_INT);
    check_u8("compute set", SCHED_TAG_COMPUTE_INT, fake_slot.compute_dense);
    sched_tag_compute_set(SCHED_TAG_COMPUTE_INT | SCHED_TAG_COMPUTE_SIMD);
    check_u8("compute overwrite",
             SCHED_TAG_COMPUTE_INT | SCHED_TAG_COMPUTE_SIMD,
             fake_slot.compute_dense);
    sched_tag_compute_set(SCHED_TAG_COMPUTE_NONE);
    check_u8("compute clear", SCHED_TAG_COMPUTE_NONE,
             fake_slot.compute_dense);

    reset_slot();
    sched_tag_compute_set(SCHED_TAG_COMPUTE_INT);
    check_u8("compute unknown bit rejected", 0,
             sched_tag_compute_set(1U << 7));
    check_u8("compute unknown bit keeps state", SCHED_TAG_COMPUTE_INT,
             fake_slot.compute_dense);
    check_u8("compute multi-bit valid", 1,
             sched_tag_compute_set(SCHED_TAG_COMPUTE_INT |
                                   SCHED_TAG_COMPUTE_SIMD));
    check_u8("compute multi-bit state",
             SCHED_TAG_COMPUTE_INT | SCHED_TAG_COMPUTE_SIMD,
             fake_slot.compute_dense);

    /* --- unshared: set / overwrite / _id / clear --- */
    reset_slot();
    sched_tag_unshared_set(&lock_a, SCHED_TAG_UNSHARED_HELD);
    check_u8("unshared set state", SCHED_TAG_UNSHARED_HELD,
             fake_slot.unshared);
    check_key("unshared set key", key_a, fake_slot.unshared_magic);
    sched_tag_unshared_set(&lock_b, SCHED_TAG_UNSHARED_HELD);
    check_key("unshared overwrite key", key_b, fake_slot.unshared_magic);
    sched_tag_unshared_set_id(gid, SCHED_TAG_UNSHARED_HELD);
    check_u8("unshared _id state",
             SCHED_TAG_UNSHARED_HELD | SCHED_TAG_UNSHARED_GLOBAL,
             fake_slot.unshared);
    check_key("unshared _id key", gid, fake_slot.unshared_magic);
    sched_tag_unshared_clear();
    check_u8("unshared clear state", SCHED_TAG_UNSHARED_NONE,
             fake_slot.unshared);
    check_key("unshared clear key", 0, fake_slot.unshared_magic);

    reset_slot();
    check_u8("unshared WAIT set", 1,
             sched_tag_unshared_set(&lock_a, SCHED_TAG_UNSHARED_WAIT));
    check_u8("unshared WAIT state", SCHED_TAG_UNSHARED_WAIT,
             fake_slot.unshared);
    check_key("unshared WAIT key", key_a, fake_slot.unshared_magic);
    check_u8("unshared HELD|WAIT rejected", 0,
             sched_tag_unshared_set(&lock_a, SCHED_TAG_UNSHARED_HELD |
                                             SCHED_TAG_UNSHARED_WAIT));
    check_u8("unshared HELD|WAIT keeps state", SCHED_TAG_UNSHARED_WAIT,
             fake_slot.unshared);
    check_key("unshared HELD|WAIT keeps key", key_a,
              fake_slot.unshared_magic);
    check_u8("unshared unknown role rejected", 0,
             sched_tag_unshared_set(&lock_a, 1U << 5));
    check_u8("unshared unknown role keeps state", SCHED_TAG_UNSHARED_WAIT,
             fake_slot.unshared);
    check_key("unshared unknown role keeps key", key_a,
              fake_slot.unshared_magic);
    check_u8("unshared GLOBAL role rejected", 0,
             sched_tag_unshared_set(&lock_a, SCHED_TAG_UNSHARED_GLOBAL));
    check_u8("unshared NONE clears", 1,
             sched_tag_unshared_set(&lock_a, SCHED_TAG_UNSHARED_NONE));
    check_u8("unshared NONE state", SCHED_TAG_UNSHARED_NONE,
             fake_slot.unshared);
    check_key("unshared NONE key", 0, fake_slot.unshared_magic);

    /* --- atomic: seed / add / exact-set probe / clear --- */
    reset_slot();
    sched_tag_atomic_set(&atomic_a);
    check_u8("atomic set state", SCHED_TAG_ATOMIC_DENSE,
             fake_slot.atomic_dense);
    check_key("atomic set key", ka, fake_slot.atomic_magic);
    check_u8("atomic add applied", 1, sched_tag_atomic_add(&atomic_b));
    check_key("atomic add hash", ka ^ kb, fake_slot.atomic_magic);
    check_u8("atomic exact probe", 1,
             sched_tag_test_key(ATOMIC_DENSE, ka ^ kb));
    check_u8("atomic single probe is false", 0,
             sched_tag_test_magic(ATOMIC_DENSE, &atomic_a));
    check_u8("atomic clear reports data", 1, sched_tag_atomic_clear());
    check_u8("atomic clear state", SCHED_TAG_ATOMIC_NONE,
             fake_slot.atomic_dense);
    check_key("atomic clear key", 0, fake_slot.atomic_magic);
    check_u8("atomic second clear reports nothing", 0,
             sched_tag_atomic_clear());

    reset_slot();
    check_u8("atomic add without set rejected", 0,
             sched_tag_atomic_add(&atomic_a));
    sched_tag_atomic_set(NULL);
    check_u8("atomic NULL seed state", SCHED_TAG_ATOMIC_DENSE,
             fake_slot.atomic_dense);
    check_key("atomic NULL seed key", 0, fake_slot.atomic_magic);
    check_u8("atomic NULL seed add", 1, sched_tag_atomic_add(&atomic_a));
    check_key("atomic NULL seed hash", ka, fake_slot.atomic_magic);

    reset_slot();
    sched_tag_atomic_set_id(gid);
    check_u8("atomic _id state",
             SCHED_TAG_ATOMIC_DENSE | SCHED_TAG_ATOMIC_GLOBAL,
             fake_slot.atomic_dense);
    check_key("atomic _id key", gid, fake_slot.atomic_magic);
    check_u8("atomic _id add", 1, sched_tag_atomic_add_id(gid2));
    check_key("atomic _id hash", gid ^ gid2, fake_slot.atomic_magic);
    check_u8("atomic global rejects local add", 0,
             sched_tag_atomic_add(&atomic_a));
    check_key("atomic global rejects local add key", gid ^ gid2,
              fake_slot.atomic_magic);

    /* --- memory: seed / add / mode / global / clear --- */
    reset_slot();
    sched_tag_memory_set(page_a, SCHED_TAG_MEMORY_READ_MOSTLY);
    check_u8("memory set state", SCHED_TAG_MEMORY_READ_MOSTLY,
             fake_slot.memory_dense);
    check_key("memory set seed", pa, fake_slot.memory_magic);
    check_u8("memory add applied", 1, sched_tag_memory_add(page_b));
    check_key("memory add hash", pa ^ pb, fake_slot.memory_magic);
    check_u8("memory clear reports data", 1, sched_tag_memory_clear());
    check_u8("memory clear state", SCHED_TAG_MEMORY_NONE,
             fake_slot.memory_dense);
    check_key("memory clear key", 0, fake_slot.memory_magic);

    reset_slot();
    check_u8("memory add without set rejected", 0,
             sched_tag_memory_add(page_a));
    sched_tag_memory_set(NULL, SCHED_TAG_MEMORY_WRITE_HEAVY);
    check_u8("memory NULL seed state", SCHED_TAG_MEMORY_WRITE_HEAVY,
             fake_slot.memory_dense);
    check_key("memory NULL seed key", 0, fake_slot.memory_magic);
    check_u8("memory NULL seed add", 1, sched_tag_memory_add(page_a));
    check_key("memory NULL seed hash", pa, fake_slot.memory_magic);

    reset_slot();
    sched_tag_memory_set_id(gid, SCHED_TAG_MEMORY_WRITE_HEAVY);
    check_u8("memory _id state",
             SCHED_TAG_MEMORY_WRITE_HEAVY | SCHED_TAG_MEMORY_GLOBAL,
             fake_slot.memory_dense);
    check_key("memory _id key", gid, fake_slot.memory_magic);
    check_u8("memory _id add", 1, sched_tag_memory_add_id(gid2));
    check_key("memory _id hash", gid ^ gid2, fake_slot.memory_magic);
    check_u8("memory global rejects local add", 0,
             sched_tag_memory_add(page_a));
    check_key("memory global rejects local add key", gid ^ gid2,
              fake_slot.memory_magic);

    reset_slot();
    sched_tag_memory_set(page_a, SCHED_TAG_MEMORY_NONE);
    check_u8("memory mode 0 clears", SCHED_TAG_MEMORY_NONE,
             fake_slot.memory_dense);
    check_key("memory mode 0 clears key", 0, fake_slot.memory_magic);

    reset_slot();
    sched_tag_memory_set(page_a, SCHED_TAG_MEMORY_READ_MOSTLY);
    check_u8("memory unknown bit rejected", 0,
             sched_tag_memory_set(page_a, 1U << 7));
    check_u8("memory unknown bit keeps state",
             SCHED_TAG_MEMORY_READ_MOSTLY, fake_slot.memory_dense);
    check_key("memory unknown bit keeps key", pa, fake_slot.memory_magic);
    check_u8("memory both modes rejected", 0,
             sched_tag_memory_set(page_a, SCHED_TAG_MEMORY_READ_MOSTLY |
                                             SCHED_TAG_MEMORY_WRITE_HEAVY));
    check_u8("memory both modes keeps state",
             SCHED_TAG_MEMORY_READ_MOSTLY, fake_slot.memory_dense);
    check_key("memory both modes keeps key", pa, fake_slot.memory_magic);
    check_u8("memory _id unknown bit rejected", 0,
             sched_tag_memory_set_id(gid, 1U << 7));

    /* --- handoff: set / overwrite / _id / NULL / clear --- */
    reset_slot();
    sched_tag_handoff_set(&handoff_q1);
    check_u8("handoff set state", SCHED_TAG_HANDOFF_ACTIVE,
             fake_slot.handoff);
    check_key("handoff set key", q1, fake_slot.handoff_magic);
    sched_tag_handoff_set(&handoff_q2);
    check_key("handoff overwrite key", q2, fake_slot.handoff_magic);
    sched_tag_handoff_set_id(gid);
    check_u8("handoff _id state",
             SCHED_TAG_HANDOFF_ACTIVE | SCHED_TAG_HANDOFF_GLOBAL,
             fake_slot.handoff);
    check_key("handoff _id key", gid, fake_slot.handoff_magic);
    sched_tag_handoff_set(NULL);
    check_u8("handoff NULL state", SCHED_TAG_HANDOFF_ACTIVE,
             fake_slot.handoff);
    check_key("handoff NULL key", 0, fake_slot.handoff_magic);
    sched_tag_handoff_clear();
    check_u8("handoff clear state", SCHED_TAG_HANDOFF_NONE,
             fake_slot.handoff);
    check_key("handoff clear key", 0, fake_slot.handoff_magic);

    /* --- scope: begin does not set, end restores --- */
    reset_slot();
    {
        struct sched_tag_scope outer = sched_tag_begin();

        check_u8("scope begin sets nothing", SCHED_TAG_HANDOFF_NONE,
                 fake_slot.handoff);

        sched_tag_compute_set(SCHED_TAG_COMPUTE_INT);
        sched_tag_handoff_set(&handoff_q1);
        check_u8("scope set compute", SCHED_TAG_COMPUTE_INT,
                 fake_slot.compute_dense);
        check_key("scope set handoff", q1, fake_slot.handoff_magic);

        struct sched_tag_scope inner = sched_tag_begin();
        sched_tag_compute_set(SCHED_TAG_COMPUTE_SIMD);
        sched_tag_handoff_set(&handoff_q2);
        sched_tag_memory_set(page_a, SCHED_TAG_MEMORY_WRITE_HEAVY);
        check_u8("scope inner compute", SCHED_TAG_COMPUTE_SIMD,
                 fake_slot.compute_dense);
        check_key("scope inner handoff", q2, fake_slot.handoff_magic);
        check_u8("scope inner memory", SCHED_TAG_MEMORY_WRITE_HEAVY,
                 fake_slot.memory_dense);

        sched_tag_end(&inner);
        check_u8("scope inner end compute", SCHED_TAG_COMPUTE_INT,
                 fake_slot.compute_dense);
        check_u8("scope inner end handoff", SCHED_TAG_HANDOFF_ACTIVE,
                 fake_slot.handoff);
        check_key("scope inner end handoff key", q1,
                  fake_slot.handoff_magic);
        check_u8("scope inner end memory", SCHED_TAG_MEMORY_NONE,
                 fake_slot.memory_dense);
        check_key("scope inner end memory key", 0, fake_slot.memory_magic);

        sched_tag_end(&outer);
        check_u8("scope outer end compute", SCHED_TAG_COMPUTE_NONE,
                 fake_slot.compute_dense);
        check_u8("scope outer end handoff", SCHED_TAG_HANDOFF_NONE,
                 fake_slot.handoff);
        check_key("scope outer end handoff key", 0,
                  fake_slot.handoff_magic);
    }

    /* --- scope: adders are restored too --- */
    reset_slot();
    {
        struct sched_tag_scope outer = sched_tag_begin();

        sched_tag_atomic_set(&atomic_a);
        sched_tag_memory_set(page_a, SCHED_TAG_MEMORY_WRITE_HEAVY);

        struct sched_tag_scope inner = sched_tag_begin();
        check_u8("scope add atomic", 1, sched_tag_atomic_add(&atomic_b));
        check_u8("scope add memory", 1, sched_tag_memory_add(page_b));
        check_key("scope add atomic hash", ka ^ kb, fake_slot.atomic_magic);
        check_key("scope add memory hash", pa ^ pb, fake_slot.memory_magic);

        sched_tag_end(&inner);
        check_key("scope add atomic restored", ka, fake_slot.atomic_magic);
        check_key("scope add memory restored", pa, fake_slot.memory_magic);

        sched_tag_end(&outer);
    }

    /* --- scope: a clear inside the scope is restored on end --- */
    reset_slot();
    {
        sched_tag_handoff_set(&handoff_q1);

        struct sched_tag_scope s = sched_tag_begin();
        sched_tag_handoff_clear();
        check_u8("scope clear inside", SCHED_TAG_HANDOFF_NONE,
                 fake_slot.handoff);
        sched_tag_end(&s);
        check_u8("scope clear restored state", SCHED_TAG_HANDOFF_ACTIVE,
                 fake_slot.handoff);
        check_key("scope clear restored key", q1,
                  fake_slot.handoff_magic);
    }

    /* --- readers --- */
    reset_slot();
    sched_tag_handoff_set(&handoff_q1);
    check_u8("get handoff", SCHED_TAG_HANDOFF_ACTIVE,
             sched_tag_get(HANDOFF));
    check_u8("test_magic handoff", 1,
             sched_tag_test_magic(HANDOFF, &handoff_q1));
    check_u8("test_magic_id handoff", 0,
             sched_tag_test_magic_id(HANDOFF, gid));

    /* --- clear_all --- */
    reset_slot();
    sched_tag_compute_set(SCHED_TAG_COMPUTE_INT);
    sched_tag_memory_set(page_a, SCHED_TAG_MEMORY_READ_MOSTLY);
    sched_tag_atomic_set(&atomic_a);
    sched_tag_unshared_set(&lock_a, SCHED_TAG_UNSHARED_HELD);
    sched_tag_handoff_set(&handoff_q1);
    sched_tag_clear_all();
    check_u8("clear_all compute", SCHED_TAG_COMPUTE_NONE,
             fake_slot.compute_dense);
    check_u8("clear_all memory", SCHED_TAG_MEMORY_NONE,
             fake_slot.memory_dense);
    check_u8("clear_all atomic", SCHED_TAG_ATOMIC_NONE,
             fake_slot.atomic_dense);
    check_u8("clear_all unshared", SCHED_TAG_UNSHARED_NONE,
             fake_slot.unshared);
    check_u8("clear_all handoff", SCHED_TAG_HANDOFF_NONE,
             fake_slot.handoff);

    printf("\n=== %s (%d failure(s)) ===\n",
           failures == 0 ? "ALL PASSED" : "SOME FAILED", failures);
    return failures != 0;
}
