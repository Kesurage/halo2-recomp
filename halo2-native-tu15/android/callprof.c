/* H2_CALLPROF test builds only: counts getenv / memcmp / memcpy calls by their caller (return address) and
 * prints the busiest callers every 10 s as "[CALLPROF] fn count bytes +0xoffset" (offset into libmain.so;
 * llvm-symbolizer on the unstripped library names the line). Linked with -Wl,--wrap=getenv,memcmp,memcpy. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <dlfcn.h>

char *__real_getenv(const char *);
int __real_memcmp(const void *, const void *, size_t);
void *__real_memcpy(void *, const void *, size_t);

#define CP_N 1024
typedef struct { uintptr_t ra; unsigned fn; volatile uint64_t calls, bytes; } CpSlot;
static CpSlot s_cp[CP_N];
static volatile int64_t s_cp_next;

static void cp_dump(void)
{
    static uintptr_t base;
    static const char *const names[3] = { "getenv", "memcmp", "memcpy" };
    int idx[CP_N], n = 0, i, j;
    if (!base) { Dl_info di; if (dladdr((void *)cp_dump, &di)) base = (uintptr_t)di.dli_fbase; }
    for (i = 0; i < CP_N; i++) if (s_cp[i].ra) idx[n++] = i;
    for (i = 0; i < n; i++)          /* top 25 by calls */
        for (j = i + 1; j < n; j++)
            if (s_cp[idx[j]].calls > s_cp[idx[i]].calls) { int t = idx[i]; idx[i] = idx[j]; idx[j] = t; }
    for (i = 0; i < n && i < 25; i++) {
        CpSlot *s = &s_cp[idx[i]];
        fprintf(stderr, "[CALLPROF] %s %llu %llu +0x%llx\n", names[s->fn], (unsigned long long)s->calls,
                (unsigned long long)s->bytes, (unsigned long long)(s->ra - base));
        s->calls = 0; s->bytes = 0;
    }
    fflush(stderr);
}

static void cp_note(uintptr_t ra, unsigned fn, size_t bytes)
{
    static volatile int64_t last;
    uint32_t h = (uint32_t)((ra ^ fn) * 0x9E3779B1u) >> 22, k;
    struct timespec ts;
    for (k = 0; k < 16; k++) {
        CpSlot *s = &s_cp[(h + k) & (CP_N - 1)];
        uintptr_t cur = __atomic_load_n(&s->ra, __ATOMIC_RELAXED);
        if (cur == 0) {
            uintptr_t z = 0;
            if (__atomic_compare_exchange_n(&s->ra, &z, ra, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) { s->fn = fn; cur = ra; }
            else cur = z;
        }
        if (cur == ra && s->fn == fn) {
            __atomic_add_fetch(&s->calls, 1, __ATOMIC_RELAXED);
            __atomic_add_fetch(&s->bytes, bytes, __ATOMIC_RELAXED);
            break;
        }
    }
    if ((__atomic_add_fetch(&s_cp_next, 1, __ATOMIC_RELAXED) & 0xFFFF) == 0) {
        clock_gettime(CLOCK_MONOTONIC, &ts);
        if (ts.tv_sec - last >= 10) { last = ts.tv_sec; cp_dump(); }
    }
}

char *__wrap_getenv(const char *n)
{
    cp_note((uintptr_t)__builtin_return_address(0), 0, 0);
    return __real_getenv(n);
}
int __wrap_memcmp(const void *a, const void *b, size_t n)
{
    cp_note((uintptr_t)__builtin_return_address(0), 1, n);
    return __real_memcmp(a, b, n);
}
void *__wrap_memcpy(void *d, const void *s, size_t n)
{
    cp_note((uintptr_t)__builtin_return_address(0), 2, n);
    return __real_memcpy(d, s, n);
}
