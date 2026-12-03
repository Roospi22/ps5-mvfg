/* pacing_math.h - the frame loop's pacing arithmetic (2026-12-03, base PS5 pacing), kept apart from the module's state
 * so that the host test (native/m3b3/tests/pacing_test.c, run_pacing_test.sh) runs the very code the module runs.
 * loop_label_inline.inc includes it; nothing here reads a global, calls the system or allocates. C and C++. */
#ifndef PACING_MATH_H
#define PACING_MATH_H
#include <stdbool.h>
#include <stdint.h>

/* how many vblanks one game frame needs (0 = no need): a 2 % margin keeps 40 fps at 119.88 Hz three vblanks */
static inline uint64_t pm_game_vblanks(uint64_t tsc_hz, uint32_t game_fps, uint64_t vb)
{
    if (!game_fps || !vb)
        return 0;
    const double need = (double)tsc_hz / (double)game_fps / (double)vb - 0.02;
    uint64_t k = need > 0.0 ? (uint64_t)need : 0;
    if ((double)k < need)
        k++;
    return k;
}

/* the limiter's period for a generated count: (gens + 1) vblanks - each frame on screen for one - and never shorter
 * than the game's frame (k vblanks, 0 = not known) */
static inline uint64_t pm_period_for(uint32_t gens, uint64_t vb, uint64_t k)
{
    return vb * (k > (uint64_t)gens + 1 ? k : (uint64_t)gens + 1);
}

/* generated frames per real frame for a measured refresh: 2 at ~120 Hz, 1 at ~60. The game's frame decides it when
 * known (k vblanks): 30 fps at 60 Hz -> 1, 40 at 120 Hz -> 2, 60 at 60 Hz -> 0. Then (base PS5 pacing, 2026-12-03)
 * lowered until the k vblanks split evenly over the gens + 1 images: 30 fps at 120 Hz (k = 4) had 2 generated in 4
 * vblanks, images held 1, 1, 2 (a 30 Hz beat, and t = 1/3, 2/3 shown at 1/4, 1/2 of the frame); with 1 generated
 * each image is held 2 vblanks (pm_out_rate_for). `uneven` (/data/ps5-fg-uneven) keeps the old choice, for an A/B. */
static inline uint32_t pm_gens_for(double hz, uint64_t k, bool uneven)
{
    uint32_t gens = hz >= 100.0 ? 2u : 1u;
    if (k)
    {
        gens = k - 1 < 2 ? (uint32_t)(k - 1) : 2u;
        while (!uneven && gens > 1 && k % (gens + 1u) != 0)
            gens--;
    }
    return gens;
}

/* VideoOut's flip rate while frame generation runs (vblanks each shown image is held, minus 1): the period's vblanks
 * split evenly over the gens + 1 images, when they do; else 0 (every vblank, as before). VideoOut's rates stop at 2.
 * 40 -> 120 (3 vblanks, 3 images) and 30 -> 60 at 60 Hz (2, 2) stay 0; 30 fps at 120 Hz with 1 generated (4, 2) is 1. */
static inline int32_t pm_out_rate_for(uint32_t gens, uint64_t period, uint64_t vb)
{
    const uint64_t iv = vb ? (period + vb / 2) / vb : 0;
    if (!gens || iv < gens + 1ull || iv % (gens + 1ull))
        return 0;
    const uint64_t per = iv / (gens + 1ull);
    return (int32_t)(per - 1 > 2 ? 2 : per - 1);
}

/* ---- the adaptive base fallback (2026-12-03, base PS5) ----
 * 40 -> 120 (40 LOCK) and UNLOCKED at 120 Hz on a base PS5 run at ~30 fps against a 3-vblank limiter: images held
 * 1, 1, 2 (or 1, 3). Only where the game measures its own frame time (a frame-rate patch: its speed is right at any
 * rate), the loop then puts a floor of 4 vblanks under the period - 1 generated frame, flip rate 1, an even 30 -> 60
 * (pm_gens_for, pm_out_rate_for) - and takes it away once the GPU has room again. Judged every ~2 s (a window):
 *  - on:  the hook's mean interval > 1.15 x the period it aims at, or >= 20 % of the intervals later than 1.25 x it
 *         (at least 20 intervals in the window);
 *  - off: label wait + chain (the GPU's frame and our chain, per frame) < 0.7 x that period for `hold` in a row -
 *         10 s, doubled (up to 320 s) each time the floor comes back within 30 s of going (a game limited by its CPU
 *         would otherwise go on and off every 12 s; so it tries again every ~5 min at most); a window without those measurements neither adds nor resets.
 * Not eligible (no frame-rate patch, a 60 Hz screen, the game's frame 4 vblanks or more already, OFF, or
 * /data/ps5-fg-noadapt): the floor goes at once and never comes. Pure: the host test drives it with interval traces. */
#define PM_ADAPT_WINDOW_NS 2000000000ull
#define PM_ADAPT_HOLD_NS 10000000000ull
#define PM_ADAPT_HOLD_MAX_NS 320000000000ull
#define PM_ADAPT_QUICK_NS 30000000000ull
#define PM_ADAPT_FLOOR_VB 4u
#define PM_ADAPT_NEVER (UINT64_MAX / 4)
struct pm_adapt
{
    int on;                   /* the floor is in force */
    uint64_t calm_ns;         /* how long the release condition has held */
    uint64_t hold_ns;         /* the calm needed to release */
    uint64_t since_change_ns; /* since the floor last went on or off (PM_ADAPT_NEVER: never) */
    uint32_t engages, releases;
};
struct pm_adapt_window
{
    uint64_t span_ns;      /* the window's length */
    uint32_t n, late;      /* hook intervals in it; those later than 1.25 x the period */
    uint64_t mean_ns;      /* their mean */
    uint32_t busy_n;       /* frames with a label wait + chain measurement */
    uint64_t busy_mean_ns; /* label wait + chain, per frame */
};
static inline void pm_adapt_init(struct pm_adapt *a)
{
    a->on = 0;
    a->calm_ns = 0;
    a->hold_ns = PM_ADAPT_HOLD_NS;
    a->since_change_ns = PM_ADAPT_NEVER;
    a->engages = a->releases = 0;
}
/* one window; target_ns = the period the loop aims at without the floor. +1: floor on, -1: off, 0: unchanged */
static inline int pm_adapt_step(struct pm_adapt *a, bool eligible, uint64_t target_ns, const struct pm_adapt_window *w)
{
    if (a->since_change_ns < PM_ADAPT_NEVER)
        a->since_change_ns += w->span_ns;
    if (!eligible || !target_ns)
    {
        if (!a->on)
            return 0;
        a->on = 0;
        a->calm_ns = 0;
        a->since_change_ns = 0;
        a->releases++;
        return -1;
    }
    if (!a->on)
    {
        if (w->n < 20)
            return 0;
        const bool slow = w->mean_ns * 100ull > target_ns * 115ull;
        const bool late = (uint64_t)w->late * 5ull >= (uint64_t)w->n;
        if (!slow && !late)
            return 0;
        /* back within 30 s of going: it went too early - wait twice as long next time */
        if (a->since_change_ns < PM_ADAPT_QUICK_NS && a->releases)
            a->hold_ns = a->hold_ns * 2 > PM_ADAPT_HOLD_MAX_NS ? PM_ADAPT_HOLD_MAX_NS : a->hold_ns * 2;
        else
            a->hold_ns = PM_ADAPT_HOLD_NS;
        a->on = 1;
        a->calm_ns = 0;
        a->since_change_ns = 0;
        a->engages++;
        return 1;
    }
    if (w->busy_n < 10)
        return 0; /* nothing measured: no evidence either way */
    if (w->busy_mean_ns * 10ull >= target_ns * 7ull)
    {
        a->calm_ns = 0;
        return 0;
    }
    a->calm_ns += w->span_ns;
    if (a->calm_ns < a->hold_ns)
        return 0;
    a->on = 0;
    a->calm_ns = 0;
    a->since_change_ns = 0;
    a->releases++;
    return -1;
}

#endif /* PACING_MATH_H */
