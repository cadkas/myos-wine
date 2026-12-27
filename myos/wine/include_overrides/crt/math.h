/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* Minimal math.h for Wine ntdll PE sources. */
#ifndef _WINE_CRT_MATH_H
#define _WINE_CRT_MATH_H

#define HUGE_VAL  __builtin_huge_val()
#define INFINITY  __builtin_inff()
#define NAN       __builtin_nanf("")

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef M_PI_2
#define M_PI_2 1.57079632679489661923
#endif
#ifndef M_PI_4
#define M_PI_4 0.78539816339744830962
#endif
#ifndef M_LN2
#define M_LN2 0.693147180559945309417
#endif
#ifndef M_SQRT2
#define M_SQRT2 1.41421356237309504880
#endif

#define isnan(x)    __builtin_isnan(x)
#define isinf(x)    __builtin_isinf(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x)  __builtin_signbit(x)

double sin(double);
double cos(double);
double tan(double);
double asin(double);
double acos(double);
double atan(double);
double atan2(double, double);
double sinh(double);
double cosh(double);
double tanh(double);
double exp(double);
double log(double);
double log10(double);
double log2(double);
double pow(double, double);
double sqrt(double);
double cbrt(double);
double ceil(double);
double floor(double);
double round(double);
double trunc(double);
double fmod(double, double);
double fabs(double);
double frexp(double, int *);
double ldexp(double, int);
double modf(double, double *);
double copysign(double, double);
double nextafter(double, double);
double remainder(double, double);
double scalbn(double, int);
int ilogb(double);
double hypot(double, double);
double erf(double);
double erfc(double);
double tgamma(double);
double lgamma(double);
double rint(double);
long lrint(double);
long long llrint(double);
long lround(double);
long long llround(double);
double nearbyint(double);
double fma(double, double, double);
double fdim(double, double);
double fmax(double, double);
double fmin(double, double);

float sinf(float);
float cosf(float);
float tanf(float);
float sqrtf(float);
float fabsf(float);
float ceilf(float);
float floorf(float);
float roundf(float);
float powf(float, float);
float expf(float);
float logf(float);
float log2f(float);
float log10f(float);
float fmodf(float, float);
float atan2f(float, float);
float acosf(float);
float asinf(float);
float atanf(float);
float copysignf(float, float);

#endif /* _WINE_CRT_MATH_H */
