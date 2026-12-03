/* me_barrier.h - cheaper barriers in our own inline blocks (2026-12-03, base PS5), shared with the host test
 * (native/m3b3/tests/me_barrier_test.c). C and C++, no state.
 *
 * Every compute dispatch the driver records ends with its 17-word in-stream barrier (ps5vk_encode_gpu_barrier,
 * driver/ps5vk_private.h): a RELEASE_MEM that flushes and writes a fence value, then a WAIT_REG_MEM64 until the fence
 * reaches it. The title ignores the PS5VK_* environment and the live flag files, so that wait is the PFP's with poll
 * 0x40 here - the driver's own note: "on the original PS5 each barrier cost ~55 us, however little it waited for" and
 * a PFP wait that had to wait was held to the next vblank, "while the barrier itself cost 0.56 us with the wait on the
 * ME". Our block's head (the copy-flag wait, ps5vk_ps5_build_inline) is already an ME wait in the game's DCB.
 *
 * mb_me_barriers rewrites exactly that barrier - all 16 fixed words, the device's fence address in both packets and
 * the same value in both - into the ME's wait (word 9: 0x06000115 -> 0x06000015, what the driver writes with
 * PS5VK_BARRIER_ME) with RADV's poll interval (word 16: 4). Nothing else in the block is touched: the head's wait has
 * no RELEASE_MEM before it, the end packets are not barriers. The dispatches' tables are CPU-written before the block
 * runs (no GPU-written indirect arguments), so the PFP running ahead of an ME wait reads nothing stale. */
#ifndef ME_BARRIER_H
#define ME_BARRIER_H
#include <stdint.h>

#define MB_RELEASE_HEADER 0xc0064900u /* PS5VK_GPU_BARRIER_RELEASE_HEADER */
#define MB_RELEASE_EVENT 0x0000c52du  /* PS5VK_GPU_BARRIER_RELEASE_EVENT */
#define MB_RELEASE_DATA 0x20000000u   /* PS5VK_GPU_BARRIER_RELEASE_DATA */
#define MB_WAIT_HEADER 0xc0079300u    /* PS5VK_GPU_BARRIER_WAIT_HEADER */
#define MB_WAIT_PFP 0x06000115u       /* PS5VK_GPU_BARRIER_WAIT_GEQUAL: GEQUAL, memory, the PFP */
#define MB_WAIT_ME 0x06000015u        /* the same with PS5VK_GPU_BARRIER_WAIT_PFP (0x100) cleared: the ME */
#define MB_POLL_RADV 4u               /* RADV's radv_cp_wait_mem interval (the driver's vk_poll4) */
#define MB_WORDS 17u

/* the barriers with their wait on the PFP, at the device's fence, rewritten to the ME with poll 4; returns how many */
static inline uint32_t mb_me_barriers(uint32_t *w, uint32_t n, uint64_t fence)
{
    const uint32_t lo = (uint32_t)fence, hi = (uint32_t)(fence >> 32);
    uint32_t hits = 0;
    if (!w || !fence)
        return 0;
    for (uint32_t i = 0; i + MB_WORDS <= n; i++)
    {
        if (w[i] != MB_RELEASE_HEADER || w[i + 1] != MB_RELEASE_EVENT || w[i + 2] != MB_RELEASE_DATA ||
            w[i + 3] != lo || w[i + 4] != hi || w[i + 6] != 0u || w[i + 7] != 0u || w[i + 8] != MB_WAIT_HEADER ||
            w[i + 9] != MB_WAIT_PFP || w[i + 10] != lo || w[i + 11] != hi || w[i + 12] != w[i + 5] ||
            w[i + 13] != 0u || w[i + 14] != 0xffffffffu || w[i + 15] != 0xffffffffu || w[i + 16] == 0u ||
            w[i + 16] > 0xffffu)
            continue;
        w[i + 9] = MB_WAIT_ME;
        w[i + 16] = MB_POLL_RADV;
        hits++;
        i += MB_WORDS - 1;
    }
    return hits;
}

/* the barriers in a block, whichever engine they wait on: the RELEASE_MEM at the device's fence followed by a WAIT_REG_MEM64
 * header. The count the rewrite should match - a dispatch recorded without its barrier (FSR3's batched passes, the
 * driver's compute barrier switched off around one dispatch) has none to rewrite, so the dispatches are not it. A
 * barrier counted here that mb_me_barriers did not rewrite is one whose wait is not the shape it expects. */
static inline uint32_t mb_count_barriers(const uint32_t *w, uint32_t n, uint64_t fence)
{
    const uint32_t lo = (uint32_t)fence, hi = (uint32_t)(fence >> 32);
    uint32_t c = 0;
    if (!w || !fence)
        return 0;
    for (uint32_t i = 0; i + MB_WORDS <= n; i++)
    {
        if (w[i] != MB_RELEASE_HEADER || w[i + 1] != MB_RELEASE_EVENT || w[i + 2] != MB_RELEASE_DATA || w[i + 3] != lo ||
            w[i + 4] != hi || w[i + 8] != MB_WAIT_HEADER)
            continue;
        c++;
        i += MB_WORDS - 1;
    }
    return c;
}

/* the dispatches in a block, by a walk over its PM4 packets (type 3: count + 2 words, type 2: one word): the count the
 * barriers matched before 2026-12-03 (logged for reference). -1 when the walk meets anything else (a type 0 / 1 header, a packet past the end). */
static inline int32_t mb_count_dispatches(const uint32_t *w, uint32_t n)
{
    int32_t d = 0;
    uint32_t i = 0;
    while (i < n)
    {
        const uint32_t h = w[i], type = h >> 30;
        uint32_t len;
        if (h == 0xffff1000u)
            len = 1; /* a one-word type-3 NOP */
        else if (type == 3u)
        {
            len = ((h >> 16) & 0x3fffu) + 2u;
            const uint32_t op = (h >> 8) & 0xffu;
            if (op == 0x15u || op == 0x16u) /* DISPATCH_DIRECT, DISPATCH_INDIRECT */
                d++;
        }
        else if (type == 2u)
            len = 1;
        else
            return -1;
        if (len > n - i)
            return -1;
        i += len;
    }
    return d;
}

#endif /* ME_BARRIER_H */
