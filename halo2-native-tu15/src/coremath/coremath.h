/* Included first in every file of generated game code: its sin, cos... are CORE-MATH's (README.md here).
 * After math.h, so the system's own declarations stay as they are. */
#ifndef H2_COREMATH_H
#define H2_COREMATH_H
#include <math.h>
double cr_sin(double);
double cr_cos(double);
double cr_tan(double);
double cr_atan2(double, double);
double cr_log2(double);
double cr_expm1(double);
#undef sin
#undef cos
#undef tan
#undef atan2
#undef log2
#undef expm1
#define sin cr_sin
#define cos cr_cos
#define tan cr_tan
#define atan2 cr_atan2
#define log2 cr_log2
#define expm1 cr_expm1
#endif
