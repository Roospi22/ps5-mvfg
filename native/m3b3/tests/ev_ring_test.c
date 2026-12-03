/* Host test of the event trace's ring (native/m3b3/ev_ring.h, 2026-12-03): 3 producer threads and 1 consumer.
 *   bash native/m3b3/tests/run_ev_ring_test.sh
 *  - below capacity (producers slower than the consumer can take): nothing lost, each producer's lines in order;
 *  - flooded (a consumer that sleeps): lines dropped and counted, never a torn or repeated line, still in order, and
 *    taken + dropped == pushed;
 *  - a line longer than a slot is cut and still ends with '\n'. */
#define _DEFAULT_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../ev_ring.h"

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

static struct evr g_r;
static int g_per = 0, g_pause_every = 0;
static volatile int g_done = 0;

static void nap_us(long us)
{
    struct timespec t = {0, us * 1000L};
    nanosleep(&t, NULL);
}

static void *producer(void *arg)
{
    const int id = (int)(long)arg;
    for (int i = 0; i < g_per; i++)
    {
        (void)evr_push(&g_r, "%llu ms: producer %d line %d of the trace, padded to look like an event\n",
                       (unsigned long long)i * 3ull, id, i);
        if (g_pause_every && (i % g_pause_every) == 0)
            nap_us(200);
    }
    __atomic_add_fetch(&g_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/* takes lines until the producers are done and the ring is empty; checks each line and the order per producer */
static long consume(int sleep_us, long *bad)
{
    int last[3] = {-1, -1, -1};
    char line[EVR_LEN + 8];
    long got = 0;
    for (;;)
    {
        const int finished = __atomic_load_n(&g_done, __ATOMIC_ACQUIRE) == 3;
        int n;
        int any = 0;
        while ((n = evr_pop(&g_r, line, sizeof(line))) >= 0)
        {
            any = 1;
            unsigned long long ms;
            int id, i;
            if (sscanf(line, "%llu ms: producer %d line %d of the trace", &ms, &id, &i) != 3 || id < 0 || id > 2 ||
                ms != (unsigned long long)i * 3ull || n == 0 || line[n - 1] != '\n')
            {
                (*bad)++;
                continue;
            }
            if (i <= last[id])
                (*bad)++; /* out of order or repeated */
            last[id] = i;
            got++;
        }
        if (finished && !any && evr_pop(&g_r, line, sizeof(line)) < 0)
            break;
        if (sleep_us)
            nap_us(sleep_us);
    }
    return got;
}

static void run(int per, int pause_every, int consumer_sleep_us, int expect_drops)
{
    evr_init(&g_r);
    g_per = per;
    g_pause_every = pause_every;
    g_done = 0;
    pthread_t th[3];
    for (long i = 0; i < 3; i++)
        pthread_create(&th[i], NULL, producer, (void *)i);
    long bad = 0;
    const long got = consume(consumer_sleep_us, &bad);
    for (int i = 0; i < 3; i++)
        pthread_join(th[i], NULL);
    const unsigned long long drops = __atomic_load_n(&g_r.drops, __ATOMIC_ACQUIRE);
    printf("per %d pause %d sleep %d: taken %ld dropped %llu bad %ld\n", per, pause_every, consumer_sleep_us, got,
           drops, bad);
    CHECK(bad == 0, "%ld bad lines", bad);
    CHECK((unsigned long long)got + drops == 3ull * (unsigned long long)per, "taken %ld + dropped %llu != pushed %d",
          got, drops, 3 * per);
    if (expect_drops == 0)
        CHECK(drops == 0, "dropped %llu below capacity", drops);
    else
        CHECK(drops > 0, "a flooded ring dropped nothing");
}

int main(void)
{
    /* below capacity: each producer pauses, the consumer polls constantly */
    run(3000, 4, 0, 0);
    /* a burst that fits: 3 x 80 lines < 256 slots, the consumer starts late */
    {
        evr_init(&g_r);
        for (int id = 0; id < 3; id++)
            for (int i = 0; i < 80; i++)
                CHECK(evr_push(&g_r, "%llu ms: producer %d line %d of the trace\n", (unsigned long long)i * 3ull, id,
                               i) == 1,
                      "burst push refused");
        CHECK(g_r.drops == 0, "burst dropped");
        char line[EVR_LEN];
        int n = 0;
        while (evr_pop(&g_r, line, sizeof(line)) >= 0)
            n++;
        CHECK(n == 240, "burst: %d lines", n);
    }
    /* flooded: the consumer sleeps 20 ms a round (the housekeeping thread) while the producers spin */
    run(20000, 0, 20000, 1);
    /* a line longer than a slot */
    {
        evr_init(&g_r);
        char big[400];
        memset(big, 'x', sizeof(big) - 1);
        big[sizeof(big) - 1] = 0;
        CHECK(evr_push(&g_r, "%s\n", big) == 1, "long line refused");
        char line[EVR_LEN + 8];
        const int n = evr_pop(&g_r, line, sizeof(line));
        CHECK(n == (int)EVR_LEN - 1 && line[n - 1] == '\n', "long line: %d bytes", n);
        CHECK(evr_pop(&g_r, line, sizeof(line)) < 0, "ring not empty");
    }
    printf("%s (%d failures)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
