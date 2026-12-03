/* game_gone.h - a game that is closing is never touched again (2026-12-03, base PS5; the idea is LPZ Framegen's,
 * d79bc97 / c65686d). Included by the injectors that read and write the game's memory from outside: native/one/ps5fg.c,
 * native/m2r/m2inj.c, native/m3b3/m3b3c.c (each its own copy: they are separate translation units).
 *
 * proc_stopped() treated the game as gone only once sysctl had no process for its pid. Between the game starting to
 * exit and its pid disappearing, the process is still listed - exiting (P_WEXIT in ki_flag) and then a zombie (SZOMB) -
 * while its address space is being torn down, and a copy into or out of it then is what LPZ saw end in a kernel panic
 * when the game was closed. Now those two states count as gone too, and the pid is LATCHED: from then on every read,
 * write and state check for it fails at once, without another sysctl or a copy. find_game() skips exiting and zombie
 * entries, and a latched pid that later belongs to a live game again (a reused pid: a new process) is released there.
 *
 * Only the main thread of each payload calls these (the sensors thread uses locks.inc), as with proc_stopped's static
 * buffer before. The buffer is as large as before: the kernel's kinfo_proc may be longer than the SDK's. */
#ifndef GAME_GONE_H
#define GAME_GONE_H
#include <errno.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/user.h>

#ifndef P_WEXIT
#define P_WEXIT 0x02000 /* sys/proc.h: working on exiting */
#endif
#ifndef SZOMB
#define SZOMB 5 /* sys/proc.h: awaiting collection by the parent */
#endif
#ifndef SSTOP
#define SSTOP 4 /* sys/proc.h: stopped (our own SIGSTOP while a GOT slot is written) */
#endif

static pid_t g_gone_pid = 0;      /* the latched pid: never touched again */
static uint64_t g_gone_refused = 0; /* reads / writes / checks refused for it */
static int g_gone_why = 0;          /* 1 no such process, 2 exiting (P_WEXIT), 3 a zombie */

/* a process listing entry that is closing (find_game skips it) */
static inline int gg_closing(const struct kinfo_proc *ki)
{
    return (ki->ki_flag & P_WEXIT) != 0 || ki->ki_stat == SZOMB;
}
static inline void gg_latch(pid_t pid, int why)
{
    if (g_gone_pid != pid)
        g_gone_why = why;
    g_gone_pid = pid;
}
/* find_game() found `pid` live and not closing: a latched pid reused by a new process is released */
static inline void gg_found(pid_t pid)
{
    if (pid > 0 && pid == g_gone_pid)
        g_gone_pid = 0;
}
/* -1 gone (latched, unless sysctl itself failed for another reason), 1 stopped (SSTOP), 0 running */
static inline int gg_state(pid_t pid)
{
    if (pid <= 0)
        return -1;
    if (pid == g_gone_pid)
    {
        g_gone_refused++;
        return -1;
    }
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, (int)pid};
    static union
    {
        struct kinfo_proc ki;
        unsigned char raw[8192];
    } u;
    size_t len = sizeof(u);
    if (sysctl(mib, 4, &u, &len, NULL, 0) != 0)
    {
        if (errno == ESRCH)
            gg_latch(pid, 1);
        return -1; /* another error: not touched now, not latched */
    }
    if (len == 0 || u.ki.ki_pid != pid)
    {
        gg_latch(pid, 1);
        return -1;
    }
    if ((u.ki.ki_flag & P_WEXIT) != 0)
    {
        gg_latch(pid, 2);
        return -1;
    }
    if (u.ki.ki_stat == SZOMB)
    {
        gg_latch(pid, 3);
        return -1;
    }
    return u.ki.ki_stat == SSTOP;
}
/* before a copy into or out of the game: 1 = do not touch it (latched: no such process, exiting or a zombie). A sysctl
 * that failed for another reason does not refuse the copy - the copy was not checked at all before. */
static inline int gg_gone(pid_t pid)
{
    return gg_state(pid) < 0 && pid == g_gone_pid;
}
static inline const char *gg_why(void)
{
    return g_gone_why == 2 ? "exiting" : g_gone_why == 3 ? "a zombie" : "no such process";
}

#endif /* GAME_GONE_H */
