/* Host test of the ME barrier rewrite (native/m3b3/me_barrier.h, 2026-12-03).
 *   bash native/m3b3/tests/run_me_barrier_test.sh
 * Blocks of random words with N barriers from a copy of the driver's ps5vk_encode_gpu_barrier: exactly N rewrites,
 * only words 9 and 16 of each changed, near misses (one word off, another fence, already the ME's, a cut-off barrier)
 * untouched; and the PM4 walk that counts a block's dispatches. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../me_barrier.h"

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

/* ---- a copy of the driver's encoder (driver/ps5vk_private.h), as it is there ---- */
#define PS5VK_GPU_BARRIER_RELEASE_HEADER UINT32_C(0xc0064900)
#define PS5VK_GPU_BARRIER_RELEASE_EVENT UINT32_C(0x0000c52d)
#define PS5VK_GPU_BARRIER_RELEASE_DATA UINT32_C(0x20000000)
#define PS5VK_GPU_BARRIER_WAIT_HEADER UINT32_C(0xc0079300)
#define PS5VK_GPU_BARRIER_WAIT_GEQUAL UINT32_C(0x06000115)
#define PS5VK_GPU_BARRIER_WAIT_POLL UINT32_C(0x40)
#define PS5VK_GPU_BARRIER_WORDS 17
#define PS5VK_GPU_BARRIER_WAIT_PFP UINT32_C(0x100)
static inline void ps5vk_encode_gpu_barrier(uint32_t *out, uint64_t fence, uint32_t value, uint32_t poll, bool me)
{
    const uint32_t low = (uint32_t)fence, high = (uint32_t)(fence >> 32);
    out[0] = PS5VK_GPU_BARRIER_RELEASE_HEADER;
    out[1] = PS5VK_GPU_BARRIER_RELEASE_EVENT;
    out[2] = PS5VK_GPU_BARRIER_RELEASE_DATA;
    out[3] = low;
    out[4] = high;
    out[5] = value;
    out[6] = 0;
    out[7] = 0;
    out[8] = PS5VK_GPU_BARRIER_WAIT_HEADER;
    out[9] = me ? PS5VK_GPU_BARRIER_WAIT_GEQUAL & ~PS5VK_GPU_BARRIER_WAIT_PFP : PS5VK_GPU_BARRIER_WAIT_GEQUAL;
    out[10] = low;
    out[11] = high;
    out[12] = value;
    out[13] = 0;
    out[14] = UINT32_MAX;
    out[15] = UINT32_MAX;
    out[16] = poll != 0 ? poll : PS5VK_GPU_BARRIER_WAIT_POLL;
}

static uint32_t g_seed = 0x1234567u;
static uint32_t rnd(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed;
}

#define FENCE 0x00000009a3c4000ull
#define MAXW 20000

static void random_blocks(void)
{
    static uint32_t blk[MAXW], orig[MAXW];
    static uint32_t at[512];
    for (int round = 0; round < 500; round++)
    {
        const uint32_t n = 200 + rnd() % (MAXW - 200);
        for (uint32_t i = 0; i < n; i++)
            blk[i] = rnd();
        /* N barriers at random, non-overlapping places (sometimes back to back, sometimes at the very end) */
        const uint32_t want = rnd() % 60;
        uint32_t placed = 0, pos = rnd() % 8;
        while (placed < want && pos + PS5VK_GPU_BARRIER_WORDS <= n)
        {
            const uint32_t poll = (rnd() & 3) == 0 ? 0 : (rnd() & 1 ? 0x40 : 16);
            ps5vk_encode_gpu_barrier(blk + pos, FENCE, 1 + rnd() % 100000, poll, false);
            at[placed++] = pos;
            pos += PS5VK_GPU_BARRIER_WORDS + ((rnd() & 3) == 0 ? 0 : rnd() % 300);
        }
        memcpy(orig, blk, n * sizeof(uint32_t));
        const uint32_t hits = mb_me_barriers(blk, n, FENCE);
        CHECK(hits == placed, "round %d: %u rewrites, %u barriers", round, hits, placed);
        uint32_t k = 0;
        for (uint32_t i = 0; i < n; i++)
        {
            bool in_barrier = false;
            uint32_t off = 0;
            while (k < placed && at[k] + PS5VK_GPU_BARRIER_WORDS <= i)
                k++;
            if (k < placed && i >= at[k] && i < at[k] + PS5VK_GPU_BARRIER_WORDS)
                in_barrier = true, off = i - at[k];
            if (in_barrier && off == 9)
                CHECK(blk[i] == 0x06000015u, "round %d word %u: %08x not the ME's wait", round, i, blk[i]);
            else if (in_barrier && off == 16)
                CHECK(blk[i] == 4u, "round %d word %u: poll %u", round, i, blk[i]);
            else
                CHECK(blk[i] == orig[i], "round %d word %u changed %08x -> %08x", round, i, orig[i], blk[i]);
        }
    }
}

static void near_misses(void)
{
    uint32_t b[PS5VK_GPU_BARRIER_WORDS], o[PS5VK_GPU_BARRIER_WORDS];
    /* every fixed word off by one bit: untouched (words 5 and 12 are the value: both moved together stays a match) */
    for (int word = 0; word < PS5VK_GPU_BARRIER_WORDS; word++)
    {
        ps5vk_encode_gpu_barrier(b, FENCE, 77, 0x40, false);
        if (word == 5)
            continue;
        b[word] ^= 0x10u;
        if (word == 16)
            b[word] = 0; /* poll 0 is no barrier the driver writes */
        memcpy(o, b, sizeof(b));
        CHECK(mb_me_barriers(b, PS5VK_GPU_BARRIER_WORDS, FENCE) == 0, "word %d off: rewritten", word);
        CHECK(memcmp(b, o, sizeof(b)) == 0, "word %d off: changed", word);
    }
    /* another fence (not the device's): untouched */
    ps5vk_encode_gpu_barrier(b, FENCE + 0x40, 5, 0x40, false);
    memcpy(o, b, sizeof(b));
    CHECK(mb_me_barriers(b, PS5VK_GPU_BARRIER_WORDS, FENCE) == 0 && memcmp(b, o, sizeof(b)) == 0, "other fence");
    /* already on the ME (PS5VK_BARRIER_ME): untouched, its poll too */
    ps5vk_encode_gpu_barrier(b, FENCE, 5, 0x40, true);
    memcpy(o, b, sizeof(b));
    CHECK(mb_me_barriers(b, PS5VK_GPU_BARRIER_WORDS, FENCE) == 0 && memcmp(b, o, sizeof(b)) == 0, "already ME");
    /* cut off at the block's end */
    ps5vk_encode_gpu_barrier(b, FENCE, 5, 0x40, false);
    memcpy(o, b, sizeof(b));
    CHECK(mb_me_barriers(b, PS5VK_GPU_BARRIER_WORDS - 1, FENCE) == 0 && memcmp(b, o, sizeof(b)) == 0, "cut off");
    /* no fence known: nothing */
    CHECK(mb_me_barriers(b, PS5VK_GPU_BARRIER_WORDS, 0) == 0, "fence 0");
    /* the inline block's head (the copy-flag wait: WAIT_REG_MEM64 on the ME, no RELEASE_MEM before it) and the end
     * markers stay as they are */
    {
        uint32_t blk[9 + 8 + 8];
        const uint64_t flag = FENCE + 0x1000;
        const uint32_t head[9] = {0xc0079300u, 0x06000015u, (uint32_t)flag, (uint32_t)(flag >> 32), 3, 0,
                                  0xffffffffu, 0xffffffffu, 0x40};
        memcpy(blk, head, sizeof(head));
        for (int i = 9; i < 25; i++)
            blk[i] = 0xc0064900u + (uint32_t)i;
        uint32_t keep[25];
        memcpy(keep, blk, sizeof(blk));
        CHECK(mb_me_barriers(blk, 25, FENCE) == 0 && memcmp(blk, keep, sizeof(blk)) == 0, "head / end touched");
    }
}

static void dispatch_walk(void)
{
    uint32_t blk[4096];
    uint32_t n = 0;
    /* the head wait, then per dispatch: SET_SH_REG (type 3, 4 words), DISPATCH_DIRECT (type 3, 5 words), a barrier */
    const uint32_t head[9] = {0xc0079300u, 0x06000015u, 1, 0, 3, 0, 0xffffffffu, 0xffffffffu, 0x40};
    memcpy(blk, head, sizeof(head));
    n = 9;
    for (int d = 0; d < 31; d++)
    {
        blk[n++] = 0xc0027600u; /* SET_SH_REG, 2 payload words */
        blk[n++] = 0x204;
        blk[n++] = rnd();
        blk[n++] = rnd();
        blk[n++] = 0xc0031502u; /* DISPATCH_DIRECT (compute), 3 payload words */
        blk[n++] = 240;
        blk[n++] = 135;
        blk[n++] = 1;
        blk[n++] = 0x80000000u; /* a type 2 filler */
        ps5vk_encode_gpu_barrier(blk + n, FENCE, (uint32_t)d + 1, 0x40, false);
        n += PS5VK_GPU_BARRIER_WORDS;
    }
    blk[n++] = 0xffff1000u; /* the one-word NOP */
    CHECK(mb_count_dispatches(blk, n) == 31, "dispatches %d", (int)mb_count_dispatches(blk, n));
    CHECK(mb_count_barriers(blk, n, FENCE) == 31, "barriers before the rewrite %u", mb_count_barriers(blk, n, FENCE));
    CHECK(mb_me_barriers(blk, n, FENCE) == 31, "a block's 31 barriers");
    CHECK(mb_count_barriers(blk, n, FENCE) == 31, "barriers after the rewrite (ME) %u", mb_count_barriers(blk, n, FENCE));
    CHECK(mb_count_dispatches(blk, n) == 31, "the walk after the rewrite");
    blk[n++] = 0x00001234u; /* a type 0 header: the walk gives up */
    CHECK(mb_count_dispatches(blk, n) == -1, "type 0 not refused");
    blk[n - 1] = 0xc0101500u; /* a packet past the end */
    CHECK(mb_count_dispatches(blk, n) == -1, "overrun not refused");
}

/* dispatches recorded without their barrier (FSR3's batched passes): fewer barriers than dispatches, all rewritten */
static void batched(void)
{
    uint32_t blk[2048];
    uint32_t n = 0;
    for (int d = 0; d < 20; d++)
    {
        blk[n++] = 0xc0031502u;
        blk[n++] = 8;
        blk[n++] = 8;
        blk[n++] = 1;
        blk[n++] = 0x80000000u; /* a type 2 filler (DISPATCH_DIRECT's count is 3: 4 payload words with it) */
        if (d % 4 == 3) /* every fourth dispatch ends the batch with its barrier */
        {
            ps5vk_encode_gpu_barrier(blk + n, FENCE, (uint32_t)d + 1, 0x40, false);
            n += PS5VK_GPU_BARRIER_WORDS;
        }
    }
    CHECK(mb_count_dispatches(blk, n) == 20, "batched: dispatches %d", (int)mb_count_dispatches(blk, n));
    CHECK(mb_count_barriers(blk, n, FENCE) == 5, "batched: barriers %u", mb_count_barriers(blk, n, FENCE));
    CHECK(mb_me_barriers(blk, n, FENCE) == 5, "batched: rewritten");
    CHECK(mb_count_barriers(blk, n, 0x1234000ull) == 0, "batched: another fence");
}

int main(void)
{
    random_blocks();
    near_misses();
    dispatch_walk();
    batched();
    printf("%s (%d failures)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
