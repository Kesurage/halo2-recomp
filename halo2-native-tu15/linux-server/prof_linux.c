/* prof_linux.c - a sampling profiler for the Linux server and game (H2_PROF=1; 2026-12-14, the Raspberry Pi).
 * SIGPROF every millisecond of CPU time (any thread) records the interrupted instruction's address; every
 * H2_PROF seconds (1 = 30 s) the busiest addresses go to stderr as "[PROF] <share>% +0x<offset>", the offset into
 * the program: llvm-symbolizer --obj=h2server 0x<offset> (the unstripped build) names the function and line.
 * Async-signal-safe: the handler only does atomic adds into a fixed table. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/time.h>
#include <ucontext.h>
#include <sys/syscall.h>

#define PROF_N 65536                    /* power of two */
static uintptr_t s_pc[PROF_N];
static int s_tid[PROF_N];
static uint32_t s_hits[PROF_N];
static uint64_t s_total, s_lost;

static void on_prof(int sig, siginfo_t *si, void *ucv)
{
    const ucontext_t *uc = (const ucontext_t *)ucv;
    uintptr_t pc, h;
    int i, tid = (int)syscall(SYS_gettid);
    (void)sig; (void)si;
#if defined(__aarch64__)
    pc = (uintptr_t)uc->uc_mcontext.pc;
#elif defined(__x86_64__)
    pc = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
#else
    return;
#endif
    __atomic_add_fetch(&s_total, 1, __ATOMIC_RELAXED);
    h = ((pc >> 2) ^ ((uintptr_t)tid << 40)) * 0x9E3779B97F4A7C15ull;
    for (i = 0; i < 32; i++) {
        size_t k = (size_t)((h >> 40) + (uintptr_t)i) & (PROF_N - 1);
        uintptr_t cur = __atomic_load_n(&s_pc[k], __ATOMIC_ACQUIRE);
        if (!cur) {
            /* claim the slot; the tid is written before the pc is published */
            if (__atomic_compare_exchange_n(&s_pc[k], &cur, (uintptr_t)1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                s_tid[k] = tid;
                __atomic_store_n(&s_pc[k], pc, __ATOMIC_RELEASE);
                __atomic_add_fetch(&s_hits[k], 1, __ATOMIC_RELAXED);
                return;
            }
        }
        if (cur == pc && s_tid[k] == tid) { __atomic_add_fetch(&s_hits[k], 1, __ATOMIC_RELAXED); return; }
    }
    __atomic_add_fetch(&s_lost, 1, __ATOMIC_RELAXED);
}

static int cmp_hits(const void *a, const void *b)
{
    uint32_t x = s_hits[*(const int *)a], y = s_hits[*(const int *)b];
    return x < y ? 1 : x > y ? -1 : 0;
}

static void *prof_thread(void *arg)
{
    static int idx[PROF_N];
    extern char __executable_start;
    unsigned period = (unsigned)(uintptr_t)arg;
    for (;;) {
        int n = 0, i;
        uint64_t total;
        sleep(period);
        total = __atomic_exchange_n(&s_total, 0, __ATOMIC_RELAXED);
        for (i = 0; i < PROF_N; i++) if (s_hits[i]) idx[n++] = i;
        qsort(idx, (size_t)n, sizeof idx[0], cmp_hits);
        fprintf(stderr, "[PROF] %llu samples in %u s, %llu lost; busiest:\n",
                (unsigned long long)total, period,
                (unsigned long long)__atomic_exchange_n(&s_lost, 0, __ATOMIC_RELAXED));
        for (i = 0; i < n && i < 60; i++)
            fprintf(stderr, "[PROF] %5.2f%% tid %d +0x%llX\n", total ? 100.0 * s_hits[idx[i]] / total : 0.0,
                    s_tid[idx[i]], (unsigned long long)(s_pc[idx[i]] - (uintptr_t)&__executable_start));
        fflush(stderr);
        {   /* H2_PROF_DUMP=<file>: every sample's "tid hits offset" for adding up per thread and function */
            const char *dp = getenv("H2_PROF_DUMP");
            FILE *df = dp && *dp ? fopen(dp, "w") : NULL;
            if (df) {
                for (i = 0; i < n; i++)
                    if (s_pc[idx[i]] > 1)
                        fprintf(df, "%d %u %llX\n", s_tid[idx[i]], s_hits[idx[i]],
                                (unsigned long long)(s_pc[idx[i]] - (uintptr_t)&__executable_start));
                fclose(df);
            }
        }
        for (i = 0; i < PROF_N; i++) { s_hits[i] = 0; s_pc[i] = 0; }
    }
    return NULL;
}

/* from main, before the game starts: on with H2_PROF=<seconds between reports> (1 means 30) */
void h2_prof_start(void)
{
    const char *e = getenv("H2_PROF");
    struct sigaction sa;
    struct itimerval it;
    pthread_t t;
    unsigned period;
    if (!e || !*e || e[0] == '0') return;
    period = (unsigned)atoi(e);
    if (period < 5) period = 30;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_prof;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGPROF, &sa, NULL);
    memset(&it, 0, sizeof it);
    it.it_interval.tv_usec = 1000;
    it.it_value.tv_usec = 1000;
    setitimer(ITIMER_PROF, &it, NULL);
    pthread_create(&t, NULL, prof_thread, (void *)(uintptr_t)period);
    pthread_detach(t);
    fprintf(stderr, "[PROF] sampling every 1 ms of CPU time, a report every %u s\n", period);
}
