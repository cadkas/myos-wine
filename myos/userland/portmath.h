/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/*
 * portmath.h — portable C fallbacks for the x87/SSE inline-assembly math
 * routines in mathlib.c and msvcrt_math.c, used on non-x86 builds (ARM64).
 * Accuracy: ~1e-15 relative for the elementary functions after range
 * reduction; fine for application code, not a full libm replacement.
 */
#ifndef PORTMATH_H
#define PORTMATH_H

#define PM_PI      3.14159265358979323846
#define PM_PI_2    1.57079632679489661923
#define PM_LN2     0.69314718055994530942

/* the hardware instruction directly: __builtin_sqrt may compile to a call to sqrt() (errno
 * handling), which inside msvcrt's own sqrt() becomes an endless tail call */
#if defined(__aarch64__)
static inline double pm_sqrt(double x)  { double r; __asm__("fsqrt %d0, %d1" : "=w"(r) : "w"(x)); return r; }
static inline float  pm_sqrtf(float x)  { float r;  __asm__("fsqrt %s0, %s1" : "=w"(r) : "w"(x)); return r; }
#else
static inline double pm_sqrt(double x)  { return __builtin_sqrt(x); }
static inline float  pm_sqrtf(float x)  { return __builtin_sqrtf(x); }
#endif
static inline double pm_fabs(double x)  { return x < 0.0 ? -x : x; }
static inline double pm_floor(double x) {
    double t = (double)(long long)x;
    return (x < 0.0 && t != x) ? t - 1.0 : t;
}
static inline double pm_rint(double x) {             /* round to nearest, ties to even */
    double f = pm_floor(x), d = x - f;
    if (d > 0.5) return f + 1.0;
    if (d < 0.5) return f;
    return ((long long)f & 1) ? f + 1.0 : f;
}

static inline double pm_fmod(double x, double y) {
    double q;
    if (y == 0.0) return 0.0 / 0.0;
    q = x / y;
    q = (q < 0.0) ? -pm_floor(-q) : pm_floor(q);      /* truncate toward zero */
    return x - q * y;
}
static inline double pm_remainder(double x, double y) {
    if (y == 0.0) return 0.0 / 0.0;
    return x - pm_rint(x / y) * y;
}

/* sin/cos on [-pi/4, pi/4] (Taylor, 8 terms), argument reduced by multiples of pi/2 */
static inline double pm_sin_kernel(double x) {
    double x2 = x * x;
    return x * (1.0 + x2 * (-1.0 / 6 + x2 * (1.0 / 120 + x2 * (-1.0 / 5040 + x2 * (1.0 / 362880
           + x2 * (-1.0 / 39916800 + x2 * (1.0 / 6227020800.0 + x2 * (-1.0 / 1307674368000.0))))))));
}
static inline double pm_cos_kernel(double x) {
    double x2 = x * x;
    return 1.0 + x2 * (-0.5 + x2 * (1.0 / 24 + x2 * (-1.0 / 720 + x2 * (1.0 / 40320
           + x2 * (-1.0 / 3628800 + x2 * (1.0 / 479001600 + x2 * (-1.0 / 87178291200.0)))))));
}
static inline int pm_reduce(double x, double *r) {   /* x = n*pi/2 + r, |r| <= pi/4; returns n mod 4 */
    double n = pm_rint(x / PM_PI_2);
    *r = (x - n * 1.5707963267341256) - n * 6.0771005065061922e-11;   /* Cody-Waite split of pi/2 */
    return (int)((long long)n & 3);
}
static inline double pm_sin(double x) {
    double r; int q = pm_reduce(x, &r);
    switch (q) { case 0: return pm_sin_kernel(r); case 1: return pm_cos_kernel(r);
                 case 2: return -pm_sin_kernel(r); default: return -pm_cos_kernel(r); }
}
static inline double pm_cos(double x) {
    double r; int q = pm_reduce(x, &r);
    switch (q) { case 0: return pm_cos_kernel(r); case 1: return -pm_sin_kernel(r);
                 case 2: return -pm_cos_kernel(r); default: return pm_sin_kernel(r); }
}
static inline double pm_tan(double x) { return pm_sin(x) / pm_cos(x); }

/* atan: reduce to [0, 0.4142] via atan(x) = pi/2 - atan(1/x) and atan(x) = pi/6 + atan((x*sqrt3-1)/(x+sqrt3)) */
static inline double pm_atan(double x) {
    int neg = 0, inv = 0, shift = 0;
    double r, x2;
    if (x < 0.0) { neg = 1; x = -x; }
    if (x > 1.0) { inv = 1; x = 1.0 / x; }
    if (x > 0.26794919243112270647) {                 /* tan(pi/12) */
        const double s3 = 1.73205080756887729353;
        x = (x * s3 - 1.0) / (x + s3);
        shift = 1;
    }
    x2 = x * x;
    r = x * (1.0 + x2 * (-1.0 / 3 + x2 * (1.0 / 5 + x2 * (-1.0 / 7 + x2 * (1.0 / 9 + x2 * (-1.0 / 11
        + x2 * (1.0 / 13 + x2 * (-1.0 / 15 + x2 * (1.0 / 17 + x2 * (-1.0 / 19 + x2 * (1.0 / 21)))))))))));
    if (shift) r += PM_PI / 6.0;
    if (inv) r = PM_PI_2 - r;
    return neg ? -r : r;
}
static inline double pm_atan2(double y, double x) {
    if (x > 0.0) return pm_atan(y / x);
    if (x < 0.0) return (y >= 0.0) ? pm_atan(y / x) + PM_PI : pm_atan(y / x) - PM_PI;
    if (y > 0.0) return PM_PI_2;
    if (y < 0.0) return -PM_PI_2;
    return 0.0;
}

/* log: x = m * 2^e with m in [sqrt(1/2), sqrt(2)); log(m) via atanh series */
static inline double pm_log(double x) {
    union { double d; unsigned long long u; } u;
    int e;
    double m, s, s2, r;
    if (x <= 0.0) return (x == 0.0) ? -1.0 / 0.0 : 0.0 / 0.0;
    u.d = x;
    e = (int)((u.u >> 52) & 0x7FF) - 1023;
    u.u = (u.u & 0x800FFFFFFFFFFFFFULL) | (1023ULL << 52);
    m = u.d;
    if (m > 1.41421356237309504880) { m *= 0.5; e++; }
    s = (m - 1.0) / (m + 1.0);
    s2 = s * s;
    r = 2.0 * s * (1.0 + s2 * (1.0 / 3 + s2 * (1.0 / 5 + s2 * (1.0 / 7 + s2 * (1.0 / 9 + s2 * (1.0 / 11 + s2 * (1.0 / 13 + s2 * (1.0 / 15))))))));
    return r + (double)e * PM_LN2;
}
static inline double pm_log2(double x) { return pm_log(x) / PM_LN2; }

/* 2^t for the x87-style exp (t = x*log2e): 2^n * 2^f, |f| <= 0.5 via exp(f ln2) Taylor */
static inline double pm_exp2(double t) {
    union { double d; unsigned long long u; } u;
    double n, f, y, p;
    if (t > 1023.0) return 1.0 / 0.0;
    if (t < -1074.0) return 0.0;
    n = pm_rint(t);
    f = (t - n) * PM_LN2;
    p = 1.0 + f * (1.0 + f * (1.0 / 2 + f * (1.0 / 6 + f * (1.0 / 24 + f * (1.0 / 120 + f * (1.0 / 720
        + f * (1.0 / 5040 + f * (1.0 / 40320 + f * (1.0 / 362880 + f * (1.0 / 3628800))))))))));
    if (n < -1022.0) {                                 /* subnormal result: scale in two steps */
        u.u = (unsigned long long)((long long)n + 64 + 1023) << 52;
        y = u.d * p;
        return y * 5.421010862427522e-20;              /* 2^-64 */
    }
    u.u = (unsigned long long)((long long)n + 1023) << 52;
    return u.d * p;
}
static inline double pm_exp(double x) { return pm_exp2(x * 1.4426950408889634); }

#endif /* PORTMATH_H */
