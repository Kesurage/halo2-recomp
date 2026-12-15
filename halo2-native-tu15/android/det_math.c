/* Maths for the generated code that must round like the x86 builds.
 *
 * System Link runs one simulation on every machine and checks an update seed each tick, so a result that
 * differs in its last bit splits the games. Bionic's atan2 (FreeBSD's) differs from glibc's and the Windows
 * CRT's in about 17% of calls; those two agree in all but about 0.1%. Taken through bionic's 128-bit atan2l
 * and rounded once to double, the result is (all but always) the correctly rounded value, which is what
 * glibc and the CRT return too: the same ~0.1% then, measured over 200,000 game-like inputs on the ECOPAD.
 * It costs about 4.7 us a call there (atan2: 0.08 us); the call count goes to the log to keep an eye on it.
 *
 * The generated code is built with -Datan2=h2_det_atan2 (CMakeLists.txt), so this file must not be. */
#include <math.h>
#include <stdio.h>
#include <stdatomic.h>
#include <time.h>

static atomic_uint s_calls;
static atomic_long s_last_log;

double h2_det_atan2(double y, double x)
{
    unsigned n = atomic_fetch_add_explicit(&s_calls, 1, memory_order_relaxed);
    if ((n & 0xFFFF) == 0) {   /* every 65,536 calls: calls per second since the last line */
        struct timespec t;
        long now, last;
        clock_gettime(CLOCK_MONOTONIC, &t);
        now = (long)t.tv_sec;
        last = atomic_exchange(&s_last_log, now);
        if (last && now > last)
            fprintf(stderr, "[MATH] atan2 through 128-bit: %u calls, %ld per second lately\n", n + 1,
                    65536L / (now - last));
    }
    return (double)atan2l((long double)y, (long double)x);
}
