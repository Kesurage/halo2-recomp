/* prof_linux.c - a sampling profiler for the Linux server and game (H2_PROF=1; 2026-12-14, the Raspberry Pi).
 * SIGPROF every millisecond of CPU time (any thread) records the interrupted instruction's address; every
 * H2_PROF seconds (1 = 30 s) the busiest addresses go to stderr as "[PROF] <share>% +0x<offset>", the offset into
 * the program: llvm-symbolizer --obj=h2server 0x<offset> (the unstripped build) names the function and line.
 * Async-signal-safe: the handler only does atomic adds into a fixed table.
 *
 * H2_PROF_STACKS=<file>: every sample's call stack too (frame-pointer walk), one line per sample appended each
 * report: "tid pc caller caller ..." as offsets into the program, for inclusive costs per function offline.
 * Every report also says the real frame rate (frames finished per second of wall time). */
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
#include <time.h>

extern char __executable_start;
#define PROF_N 65536                    /* power of two */
static uintptr_t s_pc[PROF_N];
static int s_tid[PROF_N];
static uint32_t s_hits[PROF_N];
static uint64_t s_total, s_lost;

/* call stacks: a ring of words, per sample: tid, depth, then depth pcs */
#define ST_WORDS (1u << 22)
#define ST_DEPTH 48
static uint64_t *s_st;
static uint64_t s_st_w;                 /* words written (the handler) */
static int s_stacks;

static void stack_record(const ucontext_t *uc, int tid)
{
#if defined(__aarch64__)
    uint64_t pcs[ST_DEPTH], fp = uc->uc_mcontext.regs[29], sp = uc->uc_mcontext.sp, lr = uc->uc_mcontext.regs[30];
    uint64_t w;
    int n = 0, i;
    pcs[n++] = uc->uc_mcontext.pc;
    pcs[n++] = lr;                      /* a leaf function's caller is only in lr */
    while (n < ST_DEPTH && fp >= sp && fp < sp + (8u << 20) && !(fp & 7)) {
        uint64_t next = ((const uint64_t *)fp)[0], ret = ((const uint64_t *)fp)[1];
        if (!ret) break;
        pcs[n++] = ret;
        if (next <= fp) break;
        fp = next;
    }
    w = __atomic_fetch_add(&s_st_w, (uint64_t)n + 2, __ATOMIC_RELAXED);
    s_st[w & (ST_WORDS - 1)] = (uint64_t)tid;
    s_st[(w + 1) & (ST_WORDS - 1)] = (uint64_t)n;
    for (i = 0; i < n; i++) s_st[(w + 2 + i) & (ST_WORDS - 1)] = pcs[i];
#else
    (void)uc; (void)tid;
#endif
}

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
    if (s_stacks) stack_record(uc, tid);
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
    unsigned period = (unsigned)(uintptr_t)arg;
    uint64_t st_r = 0;
    uint32_t last_flips = 0;
    struct timespec last_t = { 0, 0 };
    extern uint32_t nv2a_pb_flips(void);
    for (;;) {
        int n = 0, i;
        uint64_t total;
        sleep(period);
        {   /* the real frame rate */
            struct timespec now;
            uint32_t fl = nv2a_pb_flips();
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (last_t.tv_sec) {
                double sec = (double)(now.tv_sec - last_t.tv_sec) + (now.tv_nsec - last_t.tv_nsec) / 1e9;
                fprintf(stderr, "[PROF] frames: %.1f per second (wall time, %u in %.0f s)\n", (fl - last_flips) / sec,
                        fl - last_flips, sec);
            }
            last_flips = fl; last_t = now;
        }
        if (s_stacks) {     /* the stacks since the last report */
            const char *sp = getenv("H2_PROF_STACKS");
            FILE *sf = fopen(sp, "a");
            uint64_t w = __atomic_load_n(&s_st_w, __ATOMIC_ACQUIRE);
            uintptr_t base = (uintptr_t)&__executable_start;
            if (w - st_r > ST_WORDS / 2) st_r = w - ST_WORDS / 2;      /* overrun: keep the newest half */
            while (sf && st_r + 2 <= w) {
                uint64_t tid = s_st[st_r & (ST_WORDS - 1)], d = s_st[(st_r + 1) & (ST_WORDS - 1)], k;
                if (d > ST_DEPTH || st_r + 2 + d > w) break;
                fprintf(sf, "%llu", (unsigned long long)tid);
                for (k = 0; k < d; k++) {
                    uint64_t pc = s_st[(st_r + 2 + k) & (ST_WORDS - 1)];
                    fprintf(sf, " %llX", (unsigned long long)(pc >= base ? pc - base : 0));
                }
                fputc('\n', sf);
                st_r += 2 + d;
            }
            if (sf) { fprintf(sf, "#report\n"); fclose(sf); }
        }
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
    if (getenv("H2_PROF_STACKS") && *getenv("H2_PROF_STACKS")) {
        s_st = calloc(ST_WORDS, sizeof *s_st);
        s_stacks = s_st != NULL;
    }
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
