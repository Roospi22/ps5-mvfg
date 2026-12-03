/* ev_ring.h - the event trace's lines, handed from the frame threads to the housekeeping thread (2026-12-03, base PS5),
 * shared with the host test (native/m3b3/tests/ev_ring_test.c). C and C++.
 *
 * EV() wrote straight to /data (open, append, close) from the game's flip thread, the present thread and the worker
 * before it raises the copy flag - exactly when the pipeline is already late, and on a base PS5 a /data call now and
 * then takes 100-200 ms (the switch cache's note in loop_label_inline.inc). Now a line is formatted at the event (its
 * time stays the event's) into a fixed slot of this ring, and the housekeeping thread appends what is ready.
 *
 * A bounded multi-producer, single-consumer ring (D. Vyukov's): each slot has a sequence number - its index while
 * free, ticket + 1 once its line is written, ticket + size once the consumer has taken it. A producer claims the next
 * ticket by compare-and-swap only when that slot is free, so it never waits for the consumer: a full ring drops the
 * line and counts it. (A plain fetch-add ticket could not drop without leaving a hole the consumer waits on forever.) */
#ifndef EV_RING_H
#define EV_RING_H
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define EVR_SLOTS 256u /* a power of two */
#define EVR_LEN 160u   /* a line, '\n' included; longer ones are cut (and still end with '\n') */
struct evr_slot
{
    uint64_t seq;
    uint32_t len;
    char text[EVR_LEN];
};
struct evr
{
    uint64_t head;  /* the next ticket a producer claims */
    uint64_t tail;  /* the next ticket the consumer takes (the consumer's own) */
    uint64_t drops; /* lines lost to a full ring */
    uint64_t pushed;
    struct evr_slot slot[EVR_SLOTS];
};

static inline void evr_init(struct evr *r)
{
    r->head = r->tail = r->drops = r->pushed = 0;
    for (uint32_t i = 0; i < EVR_SLOTS; i++)
    {
        r->slot[i].len = 0;
        __atomic_store_n(&r->slot[i].seq, (uint64_t)i, __ATOMIC_RELAXED);
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);
}

/* a producer (any thread): 1 = queued, 0 = the ring was full (counted in drops) */
static inline int evr_vpush(struct evr *r, const char *fmt, va_list ap)
{
    uint64_t pos = __atomic_load_n(&r->head, __ATOMIC_RELAXED);
    struct evr_slot *s;
    for (;;)
    {
        s = &r->slot[pos & (EVR_SLOTS - 1u)];
        const uint64_t seq = __atomic_load_n(&s->seq, __ATOMIC_ACQUIRE);
        const int64_t diff = (int64_t)(seq - pos);
        if (diff == 0)
        {
            if (__atomic_compare_exchange_n(&r->head, &pos, pos + 1, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                break;
            /* pos now holds the head another producer moved it to */
        }
        else if (diff < 0)
        {
            __atomic_add_fetch(&r->drops, 1, __ATOMIC_RELAXED);
            return 0;
        }
        else
            pos = __atomic_load_n(&r->head, __ATOMIC_RELAXED);
    }
    int n = vsnprintf(s->text, EVR_LEN, fmt, ap);
    if (n < 0)
        n = 0;
    if ((uint32_t)n >= EVR_LEN)
    {
        n = (int)EVR_LEN - 1;
        s->text[n - 1] = '\n';
    }
    s->len = (uint32_t)n;
    __atomic_add_fetch(&r->pushed, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&s->seq, pos + 1, __ATOMIC_RELEASE);
    return 1;
}
static inline int evr_push(struct evr *r, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int ok = evr_vpush(r, fmt, ap);
    va_end(ap);
    return ok;
}

/* the consumer (one thread): the next ready line into out (up to cap - 1 bytes, 0-terminated); its length, or -1
 * when nothing is ready */
static inline int evr_pop(struct evr *r, char *out, uint32_t cap)
{
    const uint64_t pos = r->tail;
    struct evr_slot *s = &r->slot[pos & (EVR_SLOTS - 1u)];
    if (__atomic_load_n(&s->seq, __ATOMIC_ACQUIRE) != pos + 1)
        return -1;
    uint32_t n = s->len < cap ? s->len : (cap ? cap - 1 : 0);
    if (cap)
    {
        memcpy(out, s->text, n);
        out[n] = 0;
    }
    __atomic_store_n(&s->seq, pos + EVR_SLOTS, __ATOMIC_RELEASE);
    r->tail = pos + 1;
    return (int)n;
}

#endif /* EV_RING_H */
