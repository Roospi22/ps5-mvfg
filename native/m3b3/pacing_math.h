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

#endif /* PACING_MATH_H */
