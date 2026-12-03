/* latency_probe.h - pad -> screen latency, end to end (2026-12-03, VibePorter's idea 2 on PR #170), shared with the host
 * test (native/m3b3/tests/latency_probe_test.c). C and C++, plain data and pure functions.
 *
 * A frame's latency starts at the game's FIRST controller read after the previous frame's flip (scePadReadState goes
 * through menu_pad_hook) and ends when that frame's REAL image is on screen. The pad hook stamps seq = the hook's
 * last published frame + 1 (the frame the game is now building); the present thread, when it submits frame seq's
 * real flip, records its flip number; and on its next jobs it asks VideoOut which flip is on screen
 * (sceVideoOutGetFlipStatus: our flips are the only ones on the handle while the loop runs, so the one on screen is
 * number vo_flips - pending - 1, as take_buffer counts it). A frame whose flip is the one on screen takes VideoOut's
 * own time of that flip (when it lies between the submit and now); one already replaced by a later flip takes the
 * time it was seen at - an upper bound, kept in its own numbers (approx_*) so it never blurs the exact ones. Nothing
 * here waits or writes into the game. */
#ifndef LATENCY_PROBE_H
#define LATENCY_PROBE_H
#include <stdbool.h>
#include <stdint.h>

#define LP_RING 16u    /* pad stamps, by frame seq */
#define LP_PENDING 8u  /* real flips submitted, not yet seen on screen */
#define LP_BUCKETS 256 /* 1 ms buckets for the 95th percentile; the last holds everything above */

struct lp_pad_stamp
{
    uint64_t seq; /* the frame it belongs to (0: none) */
    uint64_t tsc; /* the first controller read for that frame */
};
struct lp_pending
{
    uint64_t seq, flip_no, submit_tsc, pad_tsc; /* flip_no: our flip number (vo_flips before the submit) */
    bool used;
};
struct lp_stats
{
    uint64_t n, sum_ns, max_ns;                    /* exact: closed at VideoOut's own flip time */
    uint32_t hist[LP_BUCKETS];                     /* exact only */
    uint64_t approx, approx_sum_ns, approx_max_ns; /* upper bounds (closed at the time of the question) */
    uint64_t dropped, no_pad;
};

/* the pad hook: is this read the frame's first? (mark = the seq last stamped). Atomic: the game may read the
 * controller from two threads, and only one of them may take the frame's first read. */
static inline bool lp_first_read(uint64_t *mark, uint64_t frame_seq)
{
    uint64_t old = __atomic_load_n(mark, __ATOMIC_ACQUIRE);
    while (old != frame_seq)
        if (__atomic_compare_exchange_n(mark, &old, frame_seq, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return true;
    return false;
}
static inline void lp_stamp(struct lp_pad_stamp *ring, uint64_t frame_seq, uint64_t tsc)
{
    struct lp_pad_stamp *const s = &ring[frame_seq % LP_RING];
    s->tsc = tsc;
    s->seq = frame_seq;
}
/* the pad stamp of frame seq, or 0 when the ring no longer (or never) held it */
static inline uint64_t lp_pad_of(const struct lp_pad_stamp *ring, uint64_t frame_seq)
{
    const struct lp_pad_stamp *const s = &ring[frame_seq % LP_RING];
    return s->seq == frame_seq ? s->tsc : 0;
}

static inline void lp_record(struct lp_pending *p, struct lp_stats *st, uint64_t seq, uint64_t flip_no,
                             uint64_t submit_tsc, uint64_t pad_tsc)
{
    if (!pad_tsc)
    {
        st->no_pad++;
        return;
    }
    uint32_t oldest = 0;
    for (uint32_t i = 0; i < LP_PENDING; i++)
    {
        if (!p[i].used)
        {
            oldest = i;
            goto put;
        }
        if (p[i].flip_no < p[oldest].flip_no)
            oldest = i;
    }
    st->dropped++; /* full: the oldest gives way (never seen on screen in time) */
put:
    p[oldest].seq = seq, p[oldest].flip_no = flip_no, p[oldest].submit_tsc = submit_tsc, p[oldest].pad_tsc = pad_tsc;
    p[oldest].used = true;
}

static inline void lp_add(struct lp_stats *st, uint64_t ns)
{
    st->n++;
    st->sum_ns += ns;
    if (ns > st->max_ns)
        st->max_ns = ns;
    uint64_t ms = ns / 1000000ull;
    st->hist[ms < LP_BUCKETS - 1 ? ms : LP_BUCKETS - 1]++;
}

/* VideoOut says flip number on_screen is shown (since flip_tsc); now = the time of the question. ticks_per_ms converts
 * TSC ticks. Returns how many frames were closed. */
static inline uint32_t lp_check(struct lp_pending *p, struct lp_stats *st, int64_t on_screen, uint64_t flip_tsc,
                                uint64_t now, uint64_t ticks_per_ms)
{
    uint32_t closed = 0;
    if (on_screen < 0 || !ticks_per_ms)
        return 0;
    for (uint32_t i = 0; i < LP_PENDING; i++)
    {
        if (!p[i].used || (int64_t)p[i].flip_no > on_screen)
            continue;
        if ((int64_t)p[i].flip_no == on_screen && flip_tsc >= p[i].submit_tsc && flip_tsc <= now)
        {
            if (flip_tsc > p[i].pad_tsc)
                lp_add(st, (flip_tsc - p[i].pad_tsc) * 1000000ull / ticks_per_ms);
        }
        else
        {
            const uint64_t ns = now > p[i].pad_tsc ? (now - p[i].pad_tsc) * 1000000ull / ticks_per_ms : 0;
            st->approx++;
            st->approx_sum_ns += ns;
            if (ns > st->approx_max_ns)
                st->approx_max_ns = ns;
        }
        p[i].used = false;
        closed++;
    }
    return closed;
}

/* the q-th percentile (0..100) of the exact ones in ms, from the 1 ms buckets (upper edge of the bucket it falls in) */
static inline uint32_t lp_percentile_ms(const struct lp_stats *st, uint32_t q)
{
    if (!st->n)
        return 0;
    const uint64_t want = (st->n * q + 99) / 100;
    uint64_t acc = 0;
    for (uint32_t b = 0; b < LP_BUCKETS; b++)
    {
        acc += st->hist[b];
        if (acc >= want)
            return b + 1;
    }
    return LP_BUCKETS;
}

#endif /* LATENCY_PROBE_H */
