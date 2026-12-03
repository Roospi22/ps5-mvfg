/* present_guard.h - never flip a generated frame whose output set went to the next chain (2026-12-03, base PS5),
 * shared with the host model test (native/m3b3/tests/present_guard_test.c). C and C++.
 *
 * Chain k writes output set k & 1; chain k + 2 writes it again. The worker holds chain k + 2's copy flag until the
 * present thread has shown job k - but only for 30 ms: after that the flag is raised anyway (the game's stream must
 * never wait on us for long), and the CPU copy of job k's generated frames could race the GPU rewriting them - bands
 * of 128 rows (the 64KB_R_X tile rows the copy walks) from a frame two later. The worker now FORFEITS job k first:
 * g_forfeit = k, published before the flag (the GPU cannot start chain k + 2 before it). The present thread checks
 * before each generated image's copy (forfeited: skip it) and again after the copy, behind a full fence (forfeited:
 * the copy may be torn - drop it, never flip it). If the check after the copy did not see the forfeit, the forfeit
 * and with it the flag were not visible yet when every load of the copy had completed (x86: stores become visible in
 * order, loads are not moved past the fence), so the GPU had not started writing. The real frame is not affected
 * (its ring image is guarded by step 2's 500 ms). */
#ifndef PRESENT_GUARD_H
#define PRESENT_GUARD_H
#include <stdbool.h>
#include <stdint.h>

/* the worker: job `seq`'s output set goes to the next chain (call before raising that chain's copy flag) */
static inline void pg_forfeit(uint64_t *forfeit, uint64_t seq)
{
    uint64_t cur = __atomic_load_n(forfeit, __ATOMIC_RELAXED);
    while ((int64_t)(seq - cur) > 0 &&
           !__atomic_compare_exchange_n(forfeit, &cur, seq, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
    {
    }
}
/* the present thread: has job `seq` lost its generated frames? (before a copy) */
static inline bool pg_forfeited(uint64_t *forfeit, uint64_t seq)
{
    return seq != 0 && (int64_t)(__atomic_load_n(forfeit, __ATOMIC_ACQUIRE) - seq) >= 0;
}
/* the present thread: after a copy - every load of the copy complete before the check */
static inline bool pg_torn(uint64_t *forfeit, uint64_t seq)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return pg_forfeited(forfeit, seq);
}

#endif /* PRESENT_GUARD_H */
