/* Host test of the inline loop's pacing arithmetic (native/m3b3/pacing_math.h, 2026-12-03, base PS5 pacing).
 *   bash native/m3b3/tests/run_pacing_test.sh
 * 1. the table: refresh 59.94 / 119.88 Hz x the game's frame rate 30 / 40 / free x /data/ps5-fg-x2 off / on ->
 *    generated per real frame, the period in vblanks and VideoOut's flip rate, as measure_refresh picks them;
 * 2. a vblank simulator: every real frame's gens + 1 images are submitted together, once a period; a flip is shown at
 *    the first vblank at or after its submission and at least rate + 1 vblanks after the one before. Every case
 *    marked even must hold every image the same number of vblanks, and VideoOut's queue must not grow. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../pacing_math.h"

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

#define TSC_HZ 1596291048ull /* a console's sceKernelGetTscFrequency */

static uint64_t vb_for(double hz) { return (uint64_t)((double)TSC_HZ / hz + 0.5); }

/* measure_refresh's choice (loop_label_inline.inc), with its inputs as arguments */
struct choice
{
    uint32_t gens;
    uint64_t period_vb;
    int32_t rate;
};
static struct choice choose(double hz, uint32_t fps, int x2, int uneven, int gens0)
{
    const uint64_t vb = vb_for(hz);
    const uint64_t k = pm_game_vblanks(TSC_HZ, fps, vb);
    uint32_t gens = pm_gens_for(hz, k, uneven != 0);
    if (x2)
        gens = 1;
    if (gens0)
        gens = 0;
    const uint64_t period = pm_period_for(gens, vb, k);
    struct choice c = {gens, (period + vb / 2) / vb, pm_out_rate_for(gens, period, vb)};
    return c;
}

/* the vblank simulator: frames x (gens + 1) images, submitted at f * period + phase (+ jitter below one vblank);
 * returns 1 when every image after the warm-up was held the same number of vblanks (that number in *hold), and the
 * largest wait between a submission and its vblank in *lag (vblanks; grows without bound if the queue does) */
static int simulate(struct choice c, int frames, double phase, double jitter, uint64_t *hold, double *lag)
{
    const int per = (int)c.gens + 1;
    const int n = frames * per;
    int64_t *shown = (int64_t *)calloc((size_t)n + 1, sizeof(int64_t));
    double *sub = (double *)calloc((size_t)n + 1, sizeof(double));
    int64_t prev = -1000;
    uint32_t seed = 12345u;
    double maxlag = 0.0;
    for (int f = 0; f < frames; f++)
    {
        seed = seed * 1103515245u + 12345u;
        const double j = jitter * (double)((seed >> 8) & 0xffff) / 65536.0;
        const double t = (double)f * (double)c.period_vb + phase + j;
        for (int i = 0; i < per; i++)
        {
            const int idx = f * per + i;
            int64_t v = (int64_t)t;
            if ((double)v < t)
                v++;
            if (v < prev + c.rate + 1)
                v = prev + c.rate + 1;
            shown[idx] = v;
            sub[idx] = t;
            if ((double)v - t > maxlag && f > 10)
                maxlag = (double)v - t;
            prev = v;
        }
    }
    int even = 1;
    uint64_t h0 = 0;
    for (int idx = 10 * per; idx + 1 < n; idx++)
    {
        const uint64_t h = (uint64_t)(shown[idx + 1] - shown[idx]);
        if (!h0)
            h0 = h;
        else if (h != h0)
            even = 0;
    }
    *hold = h0;
    *lag = maxlag;
    free(shown);
    free(sub);
    return even;
}

struct row
{
    double hz;
    uint32_t fps;
    int x2, uneven, gens0;
    uint32_t gens;
    uint64_t period_vb;
    int32_t rate;
    int even; /* 1: every image held the same; 0: known uneven (asserted uneven, so the simulator sees the problem) */
};

int main(void)
{
    /* hz, fps, x2, uneven, gens0 -> gens, period, rate, even */
    static const struct row rows[] = {
        /* 60 Hz screen: unchanged */
        {59.94, 30, 0, 0, 0, 1, 2, 0, 1},  /* 30 -> 60 (AUTO on a base PS5) */
        {59.94, 30, 1, 0, 0, 1, 2, 0, 1},  /* x2: the same */
        {59.94, 40, 0, 0, 0, 1, 2, 0, 1},  /* 40 LOCK on a 60 Hz screen: 30 -> 60 */
        {59.94, 0, 0, 0, 0, 1, 2, 0, 1},   /* free: 1 generated, 2 vblanks */
        {59.94, 30, 0, 0, 1, 0, 2, 0, 1},  /* OFF: the game's own pace */
        /* 120 Hz screen */
        {119.88, 40, 0, 0, 0, 2, 3, 0, 1}, /* 40 -> 120: unchanged, rate 0 */
        {119.88, 30, 0, 0, 0, 1, 4, 1, 1}, /* 30 fps at 120 Hz: was gens 2, 1,1,2 -> gens 1, rate 1 (2,2) */
        {119.88, 30, 1, 0, 0, 1, 4, 1, 1}, /* x2 at 30 fps: was 1,3 -> rate 1 */
        {119.88, 30, 0, 1, 0, 2, 4, 0, 0}, /* /data/ps5-fg-uneven: the old 1,1,2 (A/B) */
        {119.88, 0, 0, 0, 0, 2, 3, 0, 1},  /* free (UNLOCKED / FULL): 3 vblanks, rate 0 */
        {119.88, 0, 1, 0, 0, 1, 2, 0, 1},  /* free + x2: 60 -> 120 */
        {119.88, 40, 1, 0, 0, 1, 3, 0, 0}, /* x2 at 40 fps: 2 images in 3 vblanks (1,2), unchanged */
        {119.88, 30, 0, 0, 1, 0, 4, 0, 1}, /* OFF at 120 Hz: one image per 4 vblanks */
    };
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
    {
        const struct row *r = &rows[i];
        const struct choice c = choose(r->hz, r->fps, r->x2, r->uneven, r->gens0);
        printf("%7.2f Hz fps %2u x2 %d uneven %d gens0 %d -> gens %u period %llu vb rate %d", r->hz, r->fps, r->x2,
               r->uneven, r->gens0, c.gens, (unsigned long long)c.period_vb, (int)c.rate);
        CHECK(c.gens == r->gens, "row %zu: gens %u, want %u", i, c.gens, r->gens);
        CHECK(c.period_vb == r->period_vb, "row %zu: period %llu vb, want %llu", i, (unsigned long long)c.period_vb,
              (unsigned long long)r->period_vb);
        CHECK(c.rate == r->rate, "row %zu: rate %d, want %d", i, (int)c.rate, (int)r->rate);
        /* the queue never grows: the images of one frame fit its period */
        CHECK((uint64_t)(c.gens + 1) * (uint64_t)(c.rate + 1) <= c.period_vb, "row %zu: %u images x %d vblanks > %llu",
              i, c.gens + 1, (int)c.rate + 1, (unsigned long long)c.period_vb);
        const double phases[] = {0.0, 0.05, 0.5, 0.95};
        for (size_t p = 0; p < sizeof(phases) / sizeof(phases[0]); p++)
        {
            uint64_t hold = 0;
            double lag = 0;
            /* jitter kept inside the vblank the phase falls in: steady submission */
            const double jit = phases[p] == 0.0 ? 0.0 : (1.0 - phases[p]) * 0.9;
            const int even = simulate(c, 10000, phases[p], jit, &hold, &lag);
            if (p == 1)
                printf(" | held %llu vb%s, lag max %.2f vb\n", (unsigned long long)hold, even ? "" : " (UNEVEN)", lag);
            if (r->even)
            {
                CHECK(even, "row %zu phase %.2f: images not held evenly", i, phases[p]);
                CHECK(hold == c.period_vb / (c.gens + 1), "row %zu: held %llu, want %llu", i,
                      (unsigned long long)hold, (unsigned long long)(c.period_vb / (c.gens + 1)));
            }
            else
                CHECK(!even, "row %zu phase %.2f: expected the uneven cadence", i, phases[p]);
            CHECK(lag < (double)c.period_vb, "row %zu phase %.2f: VideoOut's queue grows (lag %.2f vb)", i, phases[p],
                  lag);
        }
    }
    /* every game frame length a 120 Hz screen can see: the choice divides it when it can, and never overfills it */
    for (uint64_t k = 1; k <= 8; k++)
    {
        const uint64_t vb = vb_for(119.88);
        const uint32_t g = pm_gens_for(119.88, k, false);
        const uint64_t period = pm_period_for(g, vb, k);
        const int32_t rate = pm_out_rate_for(g, period, vb);
        const uint64_t iv = (period + vb / 2) / vb;
        CHECK(rate >= 0 && rate <= 2, "k %llu: rate %d", (unsigned long long)k, (int)rate);
        CHECK((uint64_t)(g + 1) * (uint64_t)(rate + 1) <= iv, "k %llu: overfills", (unsigned long long)k);
        if (k >= 2 && k <= 6 && k != 5)
            CHECK(g == 0 || iv % (g + 1) == 0, "k %llu: gens %u does not divide %llu", (unsigned long long)k, g,
                  (unsigned long long)iv);
    }
    /* out_rate_for's edges: gens 0, a period that does not divide, the cap at 2, a period a few ticks off */
    {
        const uint64_t vb = vb_for(119.88);
        CHECK(pm_out_rate_for(0, 4 * vb, vb) == 0, "gens 0 -> 0");
        CHECK(pm_out_rate_for(2, 4 * vb, vb) == 0, "4 over 3 -> 0");
        CHECK(pm_out_rate_for(1, 8 * vb, vb) == 2, "8 over 2 -> capped 2");
        CHECK(pm_out_rate_for(1, 4 * vb - 3, vb) == 1, "rounding");
        CHECK(pm_out_rate_for(1, 4 * vb, 0) == 0, "no vblank -> 0");
    }
    printf("%s (%d failures)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
