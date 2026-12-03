/* Host model test of the output-set forfeit (native/m3b3/present_guard.h, 2026-12-03): no flipped generated frame
 * is ever mixed with (or replaced by) the chain two frames later, under injected present-thread stalls.
 *   bash native/m3b3/tests/run_present_guard_test.sh
 * Three threads with the loop's protocol (loop_label_inline.inc, scaled down in time):
 *  - worker: frame seq - waits (bounded) for present_done >= seq - 2, forfeits job seq - 2 on a timeout, raises the
 *    copy flag to seq, queues the job;
 *  - "GPU": once the flag reaches seq, chain seq writes output set seq & 1 word by word (value seq), then its marker;
 *  - present: job j after its marker - for its generated image: forfeited -> skip; copy set j & 1 into a display
 *    buffer; torn (forfeited after the copy) -> drop; else flip: the image must be all j.
 * Stalls come before a copy (the image is skipped) and in the middle of one (the copy is torn and dropped). Run with
 * the guard (no bad flip allowed, both paths exercised) and without it (the race must show up: the model does
 * reproduce the problem). */
#define _DEFAULT_SOURCE
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../present_guard.h"

static int g_fail;
#define CHECK(c, ...)                                                                                                  \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(c))                                                                                                      \
        {                                                                                                              \
            g_fail++;                                                                                                  \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
        }                                                                                                              \
    } while (0)

#define WORDS 4096
#define FRAMES 1500
#define OUT_WAIT_US 3000 /* the worker's bounded wait (30 ms in the module) */

static uint64_t g_set[2][WORDS]; /* the output sets */
static uint64_t g_flag, g_marker, g_present_done, g_queued, g_forfeit;
static int g_guard;
static uint64_t g_forfeits, g_skipped, g_torn, g_flipped, g_bad;

static uint64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000ull + (uint64_t)t.tv_nsec / 1000ull;
}
static void nap_us(long us)
{
    struct timespec t = {us / 1000000L, (us % 1000000L) * 1000L};
    nanosleep(&t, NULL);
}
static uint64_t ld(uint64_t *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static void st(uint64_t *p, uint64_t v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }

static void *worker(void *arg)
{
    (void)arg;
    for (uint64_t seq = 1; seq <= FRAMES; seq++)
    {
        nap_us(300); /* the game's frame */
        /* step 2 (the ring image): present seq - 3 done - the module's 500 ms, here as long as it takes */
        while (seq > 3 && (int64_t)(ld(&g_present_done) - (seq - 3)) < 0)
            nap_us(50);
        /* step 3: present seq - 2 done, bounded */
        const uint64_t t0 = now_us();
        int late = 0;
        while (seq > 2 && (int64_t)(ld(&g_present_done) - (seq - 2)) < 0)
        {
            if (now_us() - t0 > OUT_WAIT_US)
            {
                late = 1;
                break;
            }
            nap_us(50);
        }
        if (late)
        {
            if (g_guard)
                pg_forfeit(&g_forfeit, seq - 2);
            g_forfeits++;
        }
        st(&g_flag, seq); /* the GPU may start chain seq */
        st(&g_queued, seq);
    }
    return NULL;
}

static void *gpu(void *arg)
{
    (void)arg;
    for (uint64_t seq = 1; seq <= FRAMES; seq++)
    {
        while ((int64_t)(ld(&g_flag) - seq) < 0)
            sched_yield();
        uint64_t *const o = g_set[seq & 1];
        for (int i = 0; i < WORDS; i++)
        {
            __atomic_store_n(&o[i], seq, __ATOMIC_RELAXED);
            if ((i & 511) == 511)
                sched_yield();
        }
        st(&g_marker, seq);
    }
    return NULL;
}

static void *present(void *arg)
{
    (void)arg;
    static uint64_t disp[WORDS];
    uint32_t seed = 99u;
    for (uint64_t j = 1; j <= FRAMES; j++)
    {
        while ((int64_t)(ld(&g_queued) - j) < 0 || (int64_t)(ld(&g_marker) - j) < 0)
            sched_yield();
        seed = seed * 1103515245u + 12345u;
        const uint32_t dice = (seed >> 16) % 12u;
        const long stall = OUT_WAIT_US + 500 + (long)((seed >> 8) % 4000u); /* a slow /data write, a long vblank wait */
        if (dice == 0)
            nap_us(stall); /* before the copy */
        if (g_guard && pg_forfeited(&g_forfeit, j))
            g_skipped++;
        else
        {
            const uint64_t *const o = g_set[j & 1];
            for (int i = 0; i < WORDS; i++)
            {
                disp[i] = __atomic_load_n(&o[i], __ATOMIC_RELAXED);
                if ((i & 255) == 255)
                    sched_yield();
                if (dice == 1 && i == WORDS / 2)
                    nap_us(stall); /* in the middle of the copy: the chain two later starts meanwhile */
            }
            if (g_guard && pg_torn(&g_forfeit, j))
                g_torn++;
            else
            {
                /* the flip: the image must be job j's generated frame, all of it */
                int ok = 1;
                for (int i = 0; i < WORDS; i++)
                    if (disp[i] != j)
                        ok = 0;
                g_flipped++;
                if (!ok)
                    g_bad++;
            }
        }
        st(&g_present_done, j);
    }
    return NULL;
}

static void run(int guard)
{
    memset(g_set, 0, sizeof(g_set));
    g_flag = g_marker = g_present_done = g_queued = g_forfeit = 0;
    g_forfeits = g_skipped = g_torn = g_flipped = g_bad = 0;
    g_guard = guard;
    pthread_t a, b, c;
    pthread_create(&a, NULL, worker, NULL);
    pthread_create(&b, NULL, gpu, NULL);
    pthread_create(&c, NULL, present, NULL);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    pthread_join(c, NULL);
    printf("guard %s: forfeits %llu, skipped before the copy %llu, dropped torn %llu, flipped %llu, bad flips %llu\n",
           guard ? "on " : "off", (unsigned long long)g_forfeits, (unsigned long long)g_skipped,
           (unsigned long long)g_torn, (unsigned long long)g_flipped, (unsigned long long)g_bad);
}

int main(void)
{
    run(1);
    CHECK(g_bad == 0, "guard on: %llu mixed or wrong frames flipped", (unsigned long long)g_bad);
    CHECK(g_forfeits > 0, "guard on: the stalls never forfeited a job (the model did not exercise the race)");
    CHECK(g_skipped > 0, "guard on: no job skipped before its copy");
    CHECK(g_torn > 0, "guard on: no torn copy caught after the copy (the mid-copy stalls did not exercise it)");
    CHECK(g_skipped + g_torn + g_flipped == FRAMES, "guard on: jobs %llu + %llu + %llu != %d",
          (unsigned long long)g_skipped, (unsigned long long)g_torn, (unsigned long long)g_flipped, FRAMES);
    run(0);
    CHECK(g_bad > 0, "guard off: the model never flipped a bad frame (it does not reproduce the race)");
    printf("%s (%d failures)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
