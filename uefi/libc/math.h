#pragma once
#define M_E 2.7182818284590452354
#define M_LN2 0.69314718055994530942
#define M_LN10 2.30258509299404568402
#define M_LOG2_10 3.32192809488736234787
#define M_PI 3.14159265358979323846
#define M_PI_2 1.57079632679489661923
#define M_PI_4 0.78539816339744830962
#define M_SQRT1_2 0.70710678118654752440
#define M_SQRT2 1.41421356237309504880
#define INFINITY __builtin_inff()
#define NAN __builtin_nanf("")
#define HUGE_VAL __builtin_huge_val()
#define FP_NAN 0
#define FP_INFINITE 1
#define FP_ZERO 2
#define FP_SUBNORMAL 3
#define FP_NORMAL 4
#define isnan(x) __builtin_isnan(x)
#define isinf(x) __builtin_isinf(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x) __builtin_signbit(x)
#define fpclassify(x) __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, x)
#define F1(n) double n(double); float n##f(float);
#define F2(n) double n(double, double); float n##f(float, float);
F1(sin) F1(cos) F1(tan) F1(asin) F1(acos) F1(atan) F1(sinh) F1(cosh) F1(tanh) F1(exp) F1(exp2) F1(expm1)
F1(log) F1(log2) F1(log10) F1(log1p) F1(sqrt) F1(cbrt) F1(floor) F1(ceil) F1(trunc) F1(round) F1(rint)
F1(nearbyint) F1(fabs) F1(erf)
F2(pow) F2(atan2) F2(fmod) F2(hypot) F2(copysign) F2(fmin) F2(fmax)
#undef F1
#undef F2
double ldexp(double, int); double scalbn(double, int); float ldexpf(float, int);
double frexp(double, int *); double modf(double, double *);
long lrint(double); long lrintf(float); long long llrint(double); long long llrintf(float);
long lround(double); long lroundf(float); long long llround(double);
