/* host test for latency_probe.h: bash native/m3b3/tests/run_latency_probe_test.sh */
#include "../latency_probe.h"
#include <stdio.h>
#include <string.h>

static int fails = 0;
#define CHECK(c, ...)                                                                                                  \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(c))                                                                                                      \
        {                                                                                                              \
            fails++;                                                                                                   \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
        }                                                                                                              \
    } while (0)

#define TPMS 1000ull /* 1000 ticks a ms in this test */

int main(void)
{
    /* first read per frame */
    {
        uint64_t mark = 0;
        CHECK(lp_first_read(&mark, 5), "first read of frame 5");
        CHECK(!lp_first_read(&mark, 5), "second read of frame 5");
        CHECK(lp_first_read(&mark, 6), "first read of frame 6");
        CHECK(!lp_first_read(&mark, 6) && mark == 6, "second read of frame 6");
    }
    /* stamps by seq, overwritten after LP_RING frames */
    {
        struct lp_pad_stamp ring[LP_RING];
        memset(ring, 0, sizeof ring);
        lp_stamp(ring, 3, 300);
        CHECK(lp_pad_of(ring, 3) == 300, "stamp of 3");
        CHECK(lp_pad_of(ring, 4) == 0, "no stamp of 4");
        lp_stamp(ring, 3 + LP_RING, 999);
        CHECK(lp_pad_of(ring, 3) == 0, "3 overwritten");
        CHECK(lp_pad_of(ring, 3 + LP_RING) == 999, "stamp of 3+ring");
    }
    /* a simulated session: frame k read at k*33 ms, real flip submitted 60 ms later as flip number 2k+1 (one generated
     * before it), shown 8 ms after the submit; checks at each later job */
    {
        struct lp_pending p[LP_PENDING];
        struct lp_stats st;
        memset(p, 0, sizeof p);
        memset(&st, 0, sizeof st);
        uint64_t vo_flips = 0;
        for (uint64_t k = 1; k <= 200; k++)
        {
            const uint64_t pad = k * 33 * TPMS, submit = pad + 60 * TPMS, shown_at = submit + 8 * TPMS;
            /* the present job for k: check first (the previous real flip is on screen since its shown time) */
            if (k > 1)
            {
                const uint64_t prev_shown = (k - 1) * 33 * TPMS + 68 * TPMS;
                lp_check(p, &st, (int64_t)vo_flips - 1, prev_shown, submit, TPMS);
            }
            vo_flips++; /* the generated flip */
            const uint64_t no = vo_flips;
            vo_flips++; /* the real flip */
            lp_record(p, &st, k, no, submit, pad);
            (void)shown_at;
        }
        CHECK(st.n == 199, "199 closed, got %llu", (unsigned long long)st.n);
        CHECK(st.approx == 0, "exact times, approx %llu", (unsigned long long)st.approx);
        CHECK(st.sum_ns / st.n == 68000000ull, "avg 68 ms, got %llu ns", (unsigned long long)(st.sum_ns / st.n));
        CHECK(lp_percentile_ms(&st, 95) == 69, "p95 bucket 68..69 -> 69, got %u", lp_percentile_ms(&st, 95));
        CHECK(st.dropped == 0, "no drops");
    }
    /* a flip already replaced by a later one: the time of the question, counted apart; a time outside [submit, now]
     * is not believed */
    {
        struct lp_pending p[LP_PENDING];
        struct lp_stats st;
        memset(p, 0, sizeof p);
        memset(&st, 0, sizeof st);
        lp_record(p, &st, 1, 10, 1000 * TPMS, 900 * TPMS);
        lp_check(p, &st, 12, 1100 * TPMS, 1200 * TPMS, TPMS); /* flip 12 on screen: 10 is older */
        CHECK(st.n == 0 && st.approx == 1, "approx closed, apart from the exact ones");
        CHECK(st.approx_max_ns == 300000000ull && st.approx_sum_ns == 300000000ull, "upper bound 300 ms, got %llu",
              (unsigned long long)st.approx_max_ns);
        CHECK(st.max_ns == 0 && lp_percentile_ms(&st, 95) == 0, "the exact numbers untouched");
        lp_record(p, &st, 2, 20, 2000 * TPMS, 1950 * TPMS);
        lp_check(p, &st, 19, 0, 2100 * TPMS, TPMS); /* not on screen yet */
        CHECK(st.approx == 1, "still pending");
        lp_check(p, &st, 20, 5 * TPMS, 2100 * TPMS, TPMS); /* VideoOut's time before the submit: not believed */
        CHECK(st.n == 0 && st.approx == 2, "unbelievable time -> approx");
        lp_record(p, &st, 3, 30, 3000 * TPMS, 2960 * TPMS);
        lp_check(p, &st, 30, 3010 * TPMS, 3100 * TPMS, TPMS); /* exact: 50 ms */
        CHECK(st.n == 1 && st.max_ns == 50000000ull && st.approx == 2, "an exact one beside the approx ones");
    }
    /* no pad stamp, and a full table */
    {
        struct lp_pending p[LP_PENDING];
        struct lp_stats st;
        memset(p, 0, sizeof p);
        memset(&st, 0, sizeof st);
        lp_record(p, &st, 1, 1, 10, 0);
        CHECK(st.no_pad == 1, "no pad counted");
        for (uint64_t i = 0; i < LP_PENDING + 3; i++)
            lp_record(p, &st, 10 + i, 100 + i, 1000, 900);
        CHECK(st.dropped == 3, "3 dropped, got %llu", (unsigned long long)st.dropped);
        uint64_t min = ~0ull;
        for (uint32_t i = 0; i < LP_PENDING; i++)
            if (p[i].flip_no < min)
                min = p[i].flip_no;
        CHECK(min == 103, "the oldest gave way, min %llu", (unsigned long long)min);
        CHECK(lp_check(p, &st, -1, 0, 0, TPMS) == 0, "nothing on screen");
    }
    printf("%s (%d failures)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 1 : 0;
}
