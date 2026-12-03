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

/* ---- the adaptive base fallback (pm_adapt_step), driven by synthetic traces ----
 * a trace: per 2 s window, the game's frame interval (ms, with a spread), and label wait + chain per frame (ms); the
 * floor's own effect is modelled: with the floor on, the game is held to 4 vblanks (33.4 ms) at least */
#define TARGET_NS 25025000ull /* 3 vblanks at 119.88 Hz: 40 -> 120 */
#define FLOOR_NS 33367000ull
struct trace_out
{
    int changes, engages, releases, on_at_end;
    uint64_t min_gap_ns; /* the shortest time between two changes */
};
/* interval_ms(t) and busy_ms(t): the game's frame time and its GPU work (label wait + chain) at time t (s) */
typedef double (*trace_fn)(double t, int floor_on);
static struct trace_out run_trace(trace_fn interval_ms, trace_fn busy_ms, double seconds, int eligible)
{
    struct pm_adapt a;
    pm_adapt_init(&a);
    struct trace_out o = {0, 0, 0, 0, UINT64_MAX};
    uint64_t t_ns = 0, last_change = 0;
    int have_change = 0;
    uint32_t seed = 777u;
    while (t_ns < (uint64_t)(seconds * 1e9))
    {
        const double t = (double)t_ns / 1e9;
        double iv = interval_ms(t, a.on);
        if (a.on && iv * 1e6 < (double)FLOOR_NS)
            iv = (double)FLOOR_NS / 1e6; /* the floor's limiter */
        if (!a.on && iv * 1e6 < (double)TARGET_NS)
            iv = (double)TARGET_NS / 1e6; /* the period's limiter */
        struct pm_adapt_window w = {PM_ADAPT_WINDOW_NS, 0, 0, 0, 0, 0};
        uint64_t sum = 0;
        double elapsed = 0;
        while (elapsed < 2000.0)
        {
            seed = seed * 1103515245u + 12345u;
            const double jit = ((double)((seed >> 8) & 0xffff) / 65536.0 - 0.5) * 0.1 * iv; /* +-5 % */
            const double d = iv + jit;
            elapsed += d;
            sum += (uint64_t)(d * 1e6);
            w.n++;
            if (d * 1e6 * 4 > (double)TARGET_NS * 5)
                w.late++;
        }
        w.mean_ns = sum / w.n;
        w.busy_n = w.n;
        w.busy_mean_ns = (uint64_t)(busy_ms(t, a.on) * 1e6);
        const int r = pm_adapt_step(&a, eligible != 0, TARGET_NS, &w);
        if (r)
        {
            o.changes++;
            if (have_change && t_ns - last_change < o.min_gap_ns)
                o.min_gap_ns = t_ns - last_change;
            have_change = 1;
            last_change = t_ns;
        }
        t_ns += PM_ADAPT_WINDOW_NS;
    }
    o.engages = (int)a.engages;
    o.releases = (int)a.releases;
    o.on_at_end = a.on;
    return o;
}
static double iv_base30(double t, int on) { (void)t, (void)on; return 33.4; }    /* a base PS5: 30 fps whatever */
static double iv_capable(double t, int on) { (void)t, (void)on; return 24.0; }   /* holds 40 */
static double iv_border(double t, int on) { (void)t, (void)on; return 27.5; }    /* 1.10 x: below the mark */
static double busy_heavy(double t, int on) { (void)t, (void)on; return 28.0; }   /* GPU saturated */
static double busy_light(double t, int on) { (void)t, (void)on; return 12.0; }   /* room: a CPU-limited game */
/* a heavy scene for 60 s, then a light menu (the GPU has room and the game holds 40) */
static double iv_scene(double t, int on) { (void)on; return t < 60.0 ? 33.4 : 24.0; }
static double busy_scene(double t, int on) { (void)on; return t < 60.0 ? 28.0 : 12.0; }
static void adapt_tests(void)
{
    struct trace_out o;
    /* GPU-limited at 30: the floor comes in the first window and stays */
    o = run_trace(iv_base30, busy_heavy, 120.0, 1);
    printf("adaptive: base GPU-limited -> changes %d on %d\n", o.changes, o.on_at_end);
    CHECK(o.engages == 1 && o.releases == 0 && o.on_at_end, "GPU-limited: engages %d releases %d", o.engages,
          o.releases);
    /* holds the period: never */
    o = run_trace(iv_capable, busy_light, 120.0, 1);
    CHECK(o.changes == 0, "capable: %d changes", o.changes);
    /* 1.10 x the period, few late: below the mark */
    o = run_trace(iv_border, busy_heavy, 120.0, 1);
    CHECK(o.changes == 0, "borderline: %d changes", o.changes);
    /* not eligible (stock 30 fps, a 60 Hz screen, /data/ps5-fg-noadapt): never */
    o = run_trace(iv_base30, busy_heavy, 120.0, 0);
    CHECK(o.changes == 0, "not eligible: %d changes", o.changes);
    /* a heavy scene, then room: on at once, off 10 s into the light part, and not back */
    o = run_trace(iv_scene, busy_scene, 180.0, 1);
    printf("adaptive: scene then menu -> engages %d releases %d on at end %d\n", o.engages, o.releases, o.on_at_end);
    CHECK(o.engages == 1 && o.releases == 1 && !o.on_at_end, "scene: engages %d releases %d", o.engages, o.releases);
    CHECK(o.min_gap_ns >= 60000000000ull, "scene: released after %.1f s", (double)o.min_gap_ns / 1e9);
    /* hysteresis: a game limited by its CPU at 30 (its GPU work light) - the floor goes, comes back, and the wait
     * doubles each time: at most a handful of changes in 10 minutes, never two in one window (a release that was
     * wrong costs one 2 s window of the uneven cadence before the floor is back) */
    o = run_trace(iv_base30, busy_light, 600.0, 1);
    printf("adaptive: CPU-limited 10 min -> changes %d (engages %d releases %d), shortest gap %.1f s\n", o.changes,
           o.engages, o.releases, (double)o.min_gap_ns / 1e9);
    CHECK(o.changes <= 12, "oscillation: %d changes in 10 min", o.changes);
    CHECK(o.min_gap_ns >= 2000000000ull, "oscillation: two changes %.1f s apart", (double)o.min_gap_ns / 1e9);
    {
        /* the release waits grow: 10, 20, 40, 80, 160, 320, 320 ... */
        struct pm_adapt a;
        pm_adapt_init(&a);
        struct pm_adapt_window slow = {PM_ADAPT_WINDOW_NS, 60, 60, 33400000ull, 60, 12000000ull};
        uint64_t holds[7] = {0};
        int k = 0;
        for (int i = 0; i < 4000 && k < 7; i++)
        {
            const int was = a.on;
            (void)pm_adapt_step(&a, true, TARGET_NS, &slow);
            if (!was && a.on)
                holds[k++] = a.hold_ns;
        }
        CHECK(holds[0] == 10000000000ull && holds[1] == 20000000000ull && holds[2] == 40000000000ull &&
                  holds[3] == 80000000000ull && holds[4] == 160000000000ull && holds[5] == 320000000000ull &&
                  holds[6] == 320000000000ull,
              "hold sequence %llu %llu %llu %llu %llu %llu %llu", (unsigned long long)holds[0],
              (unsigned long long)holds[1], (unsigned long long)holds[2], (unsigned long long)holds[3],
              (unsigned long long)holds[4], (unsigned long long)holds[5], (unsigned long long)holds[6]);
    }
    {
        /* too few intervals (a load, a pause): no decision; no measurements while on: no progress either way */
        struct pm_adapt a;
        pm_adapt_init(&a);
        struct pm_adapt_window few = {PM_ADAPT_WINDOW_NS, 5, 5, 60000000ull, 5, 12000000ull};
        CHECK(pm_adapt_step(&a, true, TARGET_NS, &few) == 0 && !a.on, "few intervals decided");
        struct pm_adapt_window slow = {PM_ADAPT_WINDOW_NS, 60, 0, 33400000ull, 60, 12000000ull};
        CHECK(pm_adapt_step(&a, true, TARGET_NS, &slow) == 1 && a.on, "slow mean did not engage");
        struct pm_adapt_window none = {PM_ADAPT_WINDOW_NS, 60, 60, 33400000ull, 0, 0};
        for (int i = 0; i < 20; i++)
            CHECK(pm_adapt_step(&a, true, TARGET_NS, &none) == 0, "released without measurements");
        CHECK(a.on && a.calm_ns == 0, "calm moved without measurements");
        /* 20 % late with a mean under 1.15 x: engages too */
        pm_adapt_init(&a);
        struct pm_adapt_window late = {PM_ADAPT_WINDOW_NS, 80, 16, 27000000ull, 80, 28000000ull};
        CHECK(pm_adapt_step(&a, true, TARGET_NS, &late) == 1, "20 %% late did not engage");
        /* losing eligibility releases at once */
        CHECK(pm_adapt_step(&a, false, TARGET_NS, &late) == -1 && !a.on, "ineligible did not release");
    }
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
    adapt_tests();
    printf("%s (%d failures)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
