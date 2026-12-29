/*
 * test/bench_scope.c — userspace microbenchmark for the tag API.
 *
 * The kernel slot is faked, so this isolates the pure userspace cost of
 * writing the tag payload from scheduling and syscall noise.  It compares:
 *
 *   - direct set (no scope)
 *   - scope begin/set/end (the memcpy save/restore version)
 *
 * Build & run:
 *   make bench KERNEL_HEADERS=<kernel>/include/uapi
 */

#define _GNU_SOURCE
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <x86intrin.h>

#include "../include/sched_tag.h"

/* Library-side symbols, stubbed so we can use a fake slot. */
__thread struct sched_hint *__sched_hint_ptr;
uint64_t __sched_tag_process_salt = 0x123456789ABCDEF0ULL;

struct sched_hint *__sched_hint_register(void)
{
    return __sched_hint_ptr;
}

static struct sched_hint fake_slot;
static int handoff_obj;
static int lock_obj;
static int atomic_obj;
static char page[4096] __attribute__((aligned(4096)));
static uint64_t sink;

static double tsc_hz;

static inline uint64_t rdtscp_now(void)
{
    unsigned aux;

    _mm_lfence();
    return __rdtscp(&aux);
}

static void calibrate_tsc(void)
{
    struct timespec a, b;
    uint64_t c0, c1;
    double sec;

    clock_gettime(CLOCK_MONOTONIC_RAW, &a);
    c0 = __rdtsc();
    usleep(100000);
    clock_gettime(CLOCK_MONOTONIC_RAW, &b);
    c1 = __rdtsc();
    sec = (b.tv_sec - a.tv_sec) + (b.tv_nsec - a.tv_nsec) / 1e9;
    tsc_hz = (double)(c1 - c0) / sec;
}

static inline __attribute__((always_inline)) void op_empty(void)
{
}

static inline __attribute__((always_inline)) void op_set_handoff(void)
{
    sched_tag_handoff_set(&handoff_obj);
}

static inline __attribute__((always_inline)) void op_clear_handoff(void)
{
    sched_tag_handoff_clear();
}

static inline __attribute__((always_inline)) void op_scope_handoff(void)
{
    struct sched_tag_scope s = sched_tag_begin();

    sched_tag_handoff_set(&handoff_obj);
    __asm__ __volatile__("" ::: "memory");
    sched_tag_end(&s);
}

static inline __attribute__((always_inline)) void op_scope_3(void)
{
    struct sched_tag_scope s = sched_tag_begin();

    sched_tag_handoff_set(&handoff_obj);
    sched_tag_memory_set(page, SCHED_TAG_MEMORY_WRITE_HEAVY);
    sched_tag_unshared_set(&lock_obj, SCHED_TAG_UNSHARED_HELD);
    __asm__ __volatile__("" ::: "memory");
    sched_tag_end(&s);
}

static inline __attribute__((always_inline)) void op_scope_5(void)
{
    struct sched_tag_scope s = sched_tag_begin();

    sched_tag_compute_set(SCHED_TAG_COMPUTE_INT);
    sched_tag_memory_set(page, SCHED_TAG_MEMORY_WRITE_HEAVY);
    sched_tag_atomic_set(&atomic_obj);
    sched_tag_unshared_set(&lock_obj, SCHED_TAG_UNSHARED_HELD);
    sched_tag_handoff_set(&handoff_obj);
    __asm__ __volatile__("" ::: "memory");
    sched_tag_end(&s);
}

static inline __attribute__((always_inline)) void op_set_3(void)
{
    sched_tag_handoff_set(&handoff_obj);
    sched_tag_memory_set(page, SCHED_TAG_MEMORY_WRITE_HEAVY);
    sched_tag_unshared_set(&lock_obj, SCHED_TAG_UNSHARED_HELD);
}

static inline __attribute__((always_inline)) void op_set_5(void)
{
    sched_tag_compute_set(SCHED_TAG_COMPUTE_INT);
    sched_tag_memory_set(page, SCHED_TAG_MEMORY_WRITE_HEAVY);
    sched_tag_atomic_set(&atomic_obj);
    sched_tag_unshared_set(&lock_obj, SCHED_TAG_UNSHARED_HELD);
    sched_tag_handoff_set(&handoff_obj);
}

#define WARMUP 100000
#define ITERS  2000000

static void report(const char *name, uint64_t cycles)
{
    printf("%-24s %12.2f %10.2f\n", name,
           (double)cycles / ITERS,
           (double)cycles / ITERS * 1e9 / tsc_hz);
}

#define BENCH(name, op) do {                                              \
        uint64_t i, t0, t1;                                               \
                                                                          \
        for (i = 0; i < WARMUP; i++) {                                    \
            op;                                                           \
            __asm__ __volatile__("" ::: "memory");                        \
        }                                                                 \
        t0 = rdtscp_now();                                                \
        for (i = 0; i < ITERS; i++) {                                     \
            op;                                                           \
            __asm__ __volatile__("" ::: "memory");                        \
        }                                                                 \
        t1 = rdtscp_now();                                                \
        report(name, t1 - t0);                                            \
    } while (0)

int main(void)
{
    cpu_set_t set;
    int cpu;

    __sched_hint_ptr = &fake_slot;
    calibrate_tsc();

    cpu = sched_getcpu();
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    (void)sched_setaffinity(0, sizeof(set), &set);

    printf("tsc_hz=%.0f cpu=%d iters=%d\n", tsc_hz, cpu, ITERS);
    printf("%-24s %12s %10s\n", "case", "cycles/op", "ns/op");

    BENCH("empty", op_empty());
    BENCH("set_handoff_only", op_set_handoff());
    BENCH("clear_handoff_only", op_clear_handoff());
    BENCH("scope_handoff", op_scope_handoff());
    BENCH("set_3_no_scope", op_set_3());
    BENCH("set_5_no_scope", op_set_5());
    BENCH("scope_3", op_scope_3());
    BENCH("scope_5", op_scope_5());

    sink = fake_slot.handoff_magic ^ fake_slot.memory_magic ^
           fake_slot.atomic_magic ^ fake_slot.unshared_magic;
    printf("sink=0x%llx\n", (unsigned long long)sink);

    return 0;
}
