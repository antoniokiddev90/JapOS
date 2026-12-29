#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

static uint64_t bits_of(double x) {
    uint64_t u;
    memcpy(&u, &x, sizeof(u));
    return u;
}
static double from_bits(uint64_t u) {
    double x;
    memcpy(&x, &u, sizeof(x));
    return x;
}
static int is_nan(double x) {
    return x != x;
}
static int is_inf(double x) {
    return x == HUGE_VAL || x == -HUGE_VAL;
}
double fabs(double x) {
    return from_bits(bits_of(x) & 0x7fffffffffffffffULL);
}
double copysign(double x, double y) {
    uint64_t sign = bits_of(y) & 0x8000000000000000ULL;
    return from_bits((bits_of(x) & 0x7fffffffffffffffULL) | sign);
}
double nan(const char *tagp) {
    (void)tagp;
    return from_bits(0x7ff8000000000000ULL);
}
double fmax(double x, double y) {
    if (is_nan(x)) return y;
    if (is_nan(y)) return x;
    return x > y ? x : y;
}
double fmin(double x, double y) {
    if (is_nan(x)) return y;
    if (is_nan(y)) return x;
    return x < y ? x : y;
}
double fdim(double x, double y) {
    if (is_nan(x) || is_nan(y)) return NAN;
    return x > y ? x - y : 0.0;
}
double floor(double x) {
    if (is_nan(x) || is_inf(x) || x == 0.0) return x;
    if (fabs(x) >= 4503599627370496.0) return x;
    long long i = (long long)x;
    double r = (double)i;
    if (r > x) r -= 1.0;
    return r;
}
double ceil(double x) {
    if (is_nan(x) || is_inf(x) || x == 0.0) return x;
    if (fabs(x) >= 4503599627370496.0) return x;
    long long i = (long long)x;
    double r = (double)i;
    if (r < x) r += 1.0;
    return r;
}
double trunc(double x) {
    if (is_nan(x) || is_inf(x) || x == 0.0) return x;
    if (fabs(x) >= 4503599627370496.0) return x;
    return (double)(long long)x;
}
double round(double x) {
    if (is_nan(x) || is_inf(x) || x == 0.0) return x;
    double f = floor(fabs(x));
    double r = fabs(x) - f >= 0.5 ? f + 1.0 : f;
    return copysign(r, x);
}
long lround(double x) {
    return (long)round(x);
}
long long llround(double x) {
    return (long long)round(x);
}
double rint(double x) {
    if (is_nan(x) || is_inf(x) || x == 0.0) return x;
    double f = floor(x);
    double d = x - f;
    if (d > 0.5) return f + 1.0;
    if (d < 0.5) return f;
    return fmod(f, 2.0) == 0.0 ? f : f + 1.0;
}
double nearbyint(double x) {
    return rint(x);
}
double modf(double x, double *iptr) {
    if (is_nan(x)) {
        *iptr = x;
        return x;
    }
    if (is_inf(x)) {
        *iptr = x;
        return copysign(0.0, x);
    }
    double i = trunc(x);
    *iptr = i;
    return x - i;
}
double frexp(double x, int *exp) {
    if (x == 0.0 || is_nan(x) || is_inf(x)) {
        *exp = 0;
        return x;
    }
    uint64_t u = bits_of(x);
    int e = (int)((u >> 52) & 0x7ff);
    if (e == 0) {
        double scaled = x * 18446744073709551616.0;
        double r = frexp(scaled, exp);
        *exp -= 64;
        return r;
    }
    *exp = e - 1022;
    u = (u & 0x800fffffffffffffULL) | (1022ULL << 52);
    return from_bits(u);
}
double ldexp(double x, int exp) {
    if (x == 0.0 || is_nan(x) || is_inf(x)) return x;
    while (exp > 1000) {
        x *= from_bits(0x7fe0000000000000ULL);
        exp -= 1023;
        if (is_inf(x)) {
            errno = ERANGE;
            return x;
        }
    }
    while (exp < -1000) {
        x *= from_bits(0x0010000000000000ULL);
        exp += 1022;
        if (x == 0.0) {
            errno = ERANGE;
            return x;
        }
    }
    uint64_t u = bits_of(x);
    int e = (int)((u >> 52) & 0x7ff);
    if (e == 0) {
        return ldexp(x * 18446744073709551616.0, exp - 64);
    }
    e += exp;
    if (e >= 2047) {
        errno = ERANGE;
        return copysign(HUGE_VAL, x);
    }
    if (e <= 0) {
        if (e < -54) {
            errno = ERANGE;
            return copysign(0.0, x);
        }
        uint64_t mant = (u & 0x000fffffffffffffULL) | 0x0010000000000000ULL;
        int shift = 1 - e;
        uint64_t kept = mant >> shift;
        uint64_t dropped = mant & ((1ULL << shift) - 1ULL);
        uint64_t half = 1ULL << (shift - 1);
        if (dropped > half || (dropped == half && (kept & 1ULL))) kept++;
        if (kept == 0) errno = ERANGE;
        return from_bits((u & 0x8000000000000000ULL) | kept);
    }
    u = (u & 0x800fffffffffffffULL) | ((uint64_t)e << 52);
    return from_bits(u);
}
double scalbn(double x, int n) {
    return ldexp(x, n);
}
double scalbln(double x, long n) {
    if (n > 100000) n = 100000;
    if (n < -100000) n = -100000;
    return ldexp(x, (int)n);
}
int ilogb(double x) {
    if (x == 0.0) {
        errno = EDOM;
        return FP_ILOGB0;
    }
    if (is_nan(x)) {
        errno = EDOM;
        return FP_ILOGBNAN;
    }
    if (is_inf(x)) return 2147483647;
    int e;
    frexp(x, &e);
    return e - 1;
}
double logb(double x) {
    if (x == 0.0) {
        errno = EDOM;
        return -HUGE_VAL;
    }
    if (is_inf(x)) return HUGE_VAL;
    if (is_nan(x)) return x;
    return (double)ilogb(x);
}
double nextafter(double x, double y) {
    if (is_nan(x) || is_nan(y)) return NAN;
    if (x == y) return y;
    uint64_t u = bits_of(x);
    if (x == 0.0) {
        return from_bits((bits_of(y) & 0x8000000000000000ULL) | 1ULL);
    }
    if ((y > x) == (x > 0.0)) u++;
    else u--;
    double r = from_bits(u);
    if (is_inf(r)) errno = ERANGE;
    return r;
}
double sqrt(double x) {
    if (is_nan(x)) return x;
    if (x < 0.0) {
        errno = EDOM;
        return NAN;
    }
    if (x == 0.0 || is_inf(x)) return x;
    int e;
    double m = frexp(x, &e);
    if (e & 1) {
        m *= 2.0;
        e--;
    }
    double y = (m + 1.0) * 0.5;
    for (int i = 0; i < 8; i++) y = (y + m / y) * 0.5;
    double r = ldexp(y, e / 2);
    double up = nextafter(r, HUGE_VAL);
    double down = nextafter(r, -HUGE_VAL);
    double err = fabs(r * r - x);
    if (fabs(up * up - x) < err) r = up;
    else if (fabs(down * down - x) < err) r = down;
    return r;
}
double cbrt(double x) {
    if (is_nan(x) || is_inf(x) || x == 0.0) return x;
    int e;
    double m = frexp(fabs(x), &e);
    int rem = ((e % 3) + 3) % 3;
    if (rem == 1) {
        m *= 2.0;
        e -= 1;
    } else if (rem == 2) {
        m *= 4.0;
        e -= 2;
    }
    double y = (m + 2.0) / 3.0;
    for (int i = 0; i < 12; i++) y = (2.0 * y + m / (y * y)) / 3.0;
    return copysign(ldexp(y, e / 3), x);
}
double hypot(double x, double y) {
    if (is_inf(x) || is_inf(y)) return HUGE_VAL;
    if (is_nan(x) || is_nan(y)) return NAN;
    double a = fabs(x);
    double b = fabs(y);
    if (a < b) {
        double t = a;
        a = b;
        b = t;
    }
    if (a == 0.0) return 0.0;
    double r = b / a;
    return a * sqrt(1.0 + r * r);
}
double fmod(double x, double y) {
    if (is_nan(x) || is_nan(y) || is_inf(x) || y == 0.0) {
        errno = EDOM;
        return NAN;
    }
    if (is_inf(y) || x == 0.0) return x;
    double q = trunc(x / y);
    double r = x - q * y;
    if (r != 0.0 && ((r < 0.0) != (x < 0.0))) r += copysign(fabs(y), x);
    if (fabs(r) >= fabs(y)) r = copysign(fabs(r) - fabs(y), x);
    return r;
}
double remainder(double x, double y) {
    int quo;
    return remquo(x, y, &quo);
}
double remquo(double x, double y, int *quo) {
    if (is_nan(x) || is_nan(y) || is_inf(x) || y == 0.0) {
        errno = EDOM;
        *quo = 0;
        return NAN;
    }
    if (is_inf(y)) {
        *quo = 0;
        return x;
    }
    double q = rint(x / y);
    *quo = (int)fmod(q, 128.0);
    return x - q * y;
}
double exp(double x) {
    if (is_nan(x)) return x;
    if (x == HUGE_VAL) return HUGE_VAL;
    if (x == -HUGE_VAL) return 0.0;
    if (x > 709.782712893384) {
        errno = ERANGE;
        return HUGE_VAL;
    }
    if (x < -745.1332191019411) {
        errno = ERANGE;
        return 0.0;
    }
    double kd = rint(x * 1.4426950408889634);
    int k = (int)kd;
    double r = x - kd * 6.93147180369123816490e-01;
    r -= kd * 1.90821492927058770002e-10;
    double p = 1.0 + r * (1.0 + r * (0.5 + r * (1.6666666666666666667e-01 +
        r * (4.1666666666666666667e-02 + r * (8.3333333333333333333e-03 +
        r * (1.3888888888888888889e-03 + r * (1.9841269841269841270e-04 +
        r * (2.4801587301587301587e-05 + r * (2.7557319223985890653e-06 +
        r * (2.7557319223985890653e-07 + r * (2.5052108385441718775e-08 +
        r * (2.0876756987868098979e-09 + r * 1.6059043836821614599e-10))))))))))));
    return ldexp(p, k);
}
double exp2(double x) {
    if (is_nan(x)) return x;
    if (x > 1024.0) {
        errno = ERANGE;
        return HUGE_VAL;
    }
    if (x < -1075.0) {
        errno = ERANGE;
        return 0.0;
    }
    double kd = floor(x);
    double f = x - kd;
    return ldexp(exp(f * 6.93147180559945309417e-01), (int)kd);
}
double expm1(double x) {
    if (is_nan(x)) return x;
    if (fabs(x) < 0.5) {
        double p = x * (1.0 + x * (0.5 + x * (1.6666666666666666667e-01 +
            x * (4.1666666666666666667e-02 + x * (8.3333333333333333333e-03 +
            x * (1.3888888888888888889e-03 + x * (1.9841269841269841270e-04 +
            x * (2.4801587301587301587e-05 + x * (2.7557319223985890653e-06 +
            x * (2.7557319223985890653e-07 + x * (2.5052108385441718775e-08 +
            x * (2.0876756987868098979e-09 + x * 1.6059043836821614599e-10))))))))))));
        return p;
    }
    return exp(x) - 1.0;
}
double log(double x) {
    if (is_nan(x)) return x;
    if (x < 0.0) {
        errno = EDOM;
        return NAN;
    }
    if (x == 0.0) {
        errno = ERANGE;
        return -HUGE_VAL;
    }
    if (is_inf(x)) return HUGE_VAL;
    int e;
    double m = frexp(x, &e);
    m *= 2.0;
    e -= 1;
    double s = sqrt(m);
    double t = (s - 1.0) / (s + 1.0);
    double t2 = t * t;
    double series = t * (1.0 + t2 * (3.3333333333333333333e-01 +
        t2 * (2.0000000000000000000e-01 + t2 * (1.4285714285714285714e-01 +
        t2 * (1.1111111111111111111e-01 + t2 * (9.0909090909090909091e-02 +
        t2 * (7.6923076923076923077e-02 + t2 * (6.6666666666666666667e-02 +
        t2 * (5.8823529411764705882e-02 + t2 * 5.2631578947368421053e-02)))))))));
    return (double)e * 6.93147180559945309417e-01 + 4.0 * series;
}
double log2(double x) {
    if (is_nan(x) || x < 0.0 || x == 0.0 || is_inf(x)) {
        double r = log(x);
        return is_inf(r) ? copysign(HUGE_VAL, r) : r;
    }
    int e;
    double m = frexp(x, &e);
    if (m == 0.5) return (double)(e - 1);
    return log(x) * 1.44269504088896340736;
}
double log10(double x) {
    if (is_nan(x) || x < 0.0 || x == 0.0 || is_inf(x)) {
        double r = log(x);
        return is_inf(r) ? copysign(HUGE_VAL, r) : r;
    }
    return log(x) * 4.34294481903251827651e-01;
}
double log1p(double x) {
    if (is_nan(x)) return x;
    if (x < -1.0) {
        errno = EDOM;
        return NAN;
    }
    if (x == -1.0) {
        errno = ERANGE;
        return -HUGE_VAL;
    }
    if (fabs(x) < 0.25) {
        double t = x / (2.0 + x);
        double t2 = t * t;
        double series = t * (1.0 + t2 * (3.3333333333333333333e-01 +
            t2 * (2.0000000000000000000e-01 + t2 * (1.4285714285714285714e-01 +
            t2 * (1.1111111111111111111e-01 + t2 * (9.0909090909090909091e-02 +
            t2 * (7.6923076923076923077e-02 + t2 * (6.6666666666666666667e-02 +
            t2 * 5.8823529411764705882e-02))))))));
        return 2.0 * series;
    }
    return log(1.0 + x);
}
static int is_integer(double x) {
    return isfinite(x) && x == trunc(x);
}
double pow(double x, double y) {
    if (y == 0.0) return 1.0;
    if (x == 1.0) return 1.0;
    if (is_nan(x) || is_nan(y)) return NAN;
    if (x == 0.0) {
        if (y < 0.0) {
            errno = ERANGE;
            int odd = is_integer(y) && fmod(fabs(y), 2.0) == 1.0;
            return odd ? copysign(HUGE_VAL, x) : HUGE_VAL;
        }
        int odd = is_integer(y) && fmod(fabs(y), 2.0) == 1.0;
        return odd ? x : fabs(x);
    }
    if (is_inf(y)) {
        double a = fabs(x);
        if (a == 1.0) return 1.0;
        if ((a > 1.0) == (y > 0.0)) return HUGE_VAL;
        return 0.0;
    }
    if (is_inf(x)) {
        if (y < 0.0) {
            int odd = is_integer(y) && fmod(fabs(y), 2.0) == 1.0;
            return odd ? copysign(0.0, x) : 0.0;
        }
        int odd = is_integer(y) && fmod(fabs(y), 2.0) == 1.0;
        return odd ? x : HUGE_VAL;
    }
    if (x < 0.0 && !is_integer(y)) {
        errno = EDOM;
        return NAN;
    }
    if (is_integer(y) && fabs(y) <= 1000000.0) {
        long long n = (long long)y;
        unsigned long long m = n < 0 ? (unsigned long long)(-n) : (unsigned long long)n;
        double base = x;
        double result = 1.0;
        while (m) {
            if (m & 1ULL) result *= base;
            m >>= 1;
            if (m) base *= base;
        }
        if (n < 0) result = 1.0 / result;
        if (is_inf(result)) errno = ERANGE;
        if (result == 0.0) errno = ERANGE;
        return result;
    }
    double r = exp(y * log(fabs(x)));
    if (x < 0.0) r = -r;
    if (is_inf(r) || r == 0.0) errno = ERANGE;
    return r;
}
static double reduce_pio2(double x, int *quadrant) {
    double kd = rint(x * 6.36619772367581343076e-01);
    double r = x - kd * 1.57079632673412561417e+00;
    r -= kd * 6.07710050650619224932e-11;
    r -= kd * 2.02226624871116645580e-21;
    long long k = (long long)kd;
    *quadrant = (int)(((k % 4) + 4) % 4);
    return r;
}
static double sin_poly(double x) {
    double x2 = x * x;
    return x * (1.0 + x2 * (-1.6666666666666666667e-01 +
        x2 * (8.3333333333333333333e-03 + x2 * (-1.9841269841269841270e-04 +
        x2 * (2.7557319223985890653e-06 + x2 * (-2.5052108385441718775e-08 +
        x2 * (1.6059043836821614599e-10 + x2 * -7.6471637318198164759e-13)))))));
}
static double cos_poly(double x) {
    double x2 = x * x;
    return 1.0 + x2 * (-0.5 + x2 * (4.1666666666666666667e-02 +
        x2 * (-1.3888888888888888889e-03 + x2 * (2.4801587301587301587e-05 +
        x2 * (-2.7557319223985890653e-07 + x2 * (2.0876756987868098979e-09 +
        x2 * -1.1470745597729724714e-11))))));
}
double sin(double x) {
    if (is_nan(x)) return x;
    if (is_inf(x)) {
        errno = EDOM;
        return NAN;
    }
    if (fabs(x) < 0.7853981633974483) return sin_poly(x);
    int q;
    double r = reduce_pio2(x, &q);
    switch (q) {
        case 0: return sin_poly(r);
        case 1: return cos_poly(r);
        case 2: return -sin_poly(r);
        default: return -cos_poly(r);
    }
}
double cos(double x) {
    if (is_nan(x)) return x;
    if (is_inf(x)) {
        errno = EDOM;
        return NAN;
    }
    if (fabs(x) < 0.7853981633974483) return cos_poly(x);
    int q;
    double r = reduce_pio2(x, &q);
    switch (q) {
        case 0: return cos_poly(r);
        case 1: return -sin_poly(r);
        case 2: return -cos_poly(r);
        default: return sin_poly(r);
    }
}
double tan(double x) {
    if (is_nan(x)) return x;
    if (is_inf(x)) {
        errno = EDOM;
        return NAN;
    }
    int q;
    double r = fabs(x) < 0.7853981633974483 ? x : reduce_pio2(x, &q);
    if (fabs(x) >= 0.7853981633974483 && (q & 1)) {
        double s = sin_poly(r);
        if (s == 0.0) return copysign(HUGE_VAL, x);
        return -cos_poly(r) / s;
    }
    return sin_poly(r) / cos_poly(r);
}
double atan(double x) {
    if (is_nan(x)) return x;
    if (is_inf(x)) return copysign(1.57079632679489661923, x);
    if (x == 0.0) return x;
    int neg = x < 0.0;
    double a = fabs(x);
    int invert = 0;
    if (a > 1.0) {
        a = 1.0 / a;
        invert = 1;
    }
    int halvings = 0;
    while (a > 0.125) {
        a = a / (1.0 + sqrt(1.0 + a * a));
        halvings++;
    }
    double a2 = a * a;
    double p = a * (1.0 + a2 * (-3.3333333333333333333e-01 +
        a2 * (2.0000000000000000000e-01 + a2 * (-1.4285714285714285714e-01 +
        a2 * (1.1111111111111111111e-01 + a2 * (-9.0909090909090909091e-02 +
        a2 * (7.6923076923076923077e-02 + a2 * (-6.6666666666666666667e-02 +
        a2 * (5.8823529411764705882e-02 + a2 * -5.2631578947368421053e-02)))))))));
    while (halvings-- > 0) p *= 2.0;
    if (invert) p = 1.57079632679489661923 - p;
    return neg ? -p : p;
}
double atan2(double y, double x) {
    if (is_nan(y) || is_nan(x)) return NAN;
    if (y == 0.0) {
        if (x < 0.0 || (x == 0.0 && signbit(x))) return copysign(3.14159265358979323846, y);
        return y;
    }
    if (x == 0.0) return copysign(1.57079632679489661923, y);
    if (is_inf(x) && is_inf(y)) {
        double r = x > 0.0 ? 7.85398163397448309616e-01 : 2.35619449019234492885;
        return copysign(r, y);
    }
    if (is_inf(x)) return x > 0.0 ? copysign(0.0, y) : copysign(3.14159265358979323846, y);
    if (is_inf(y)) return copysign(1.57079632679489661923, y);
    double r = atan(y / x);
    if (x < 0.0) r += y > 0.0 ? 3.14159265358979323846 : -3.14159265358979323846;
    return r;
}
double asin(double x) {
    if (is_nan(x)) return x;
    if (x > 1.0 || x < -1.0) {
        errno = EDOM;
        return NAN;
    }
    if (x == 1.0) return 1.57079632679489661923;
    if (x == -1.0) return -1.57079632679489661923;
    return atan2(x, sqrt(1.0 - x * x));
}
double acos(double x) {
    if (is_nan(x)) return x;
    if (x > 1.0 || x < -1.0) {
        errno = EDOM;
        return NAN;
    }
    return atan2(sqrt(1.0 - x * x), x);
}
double sinh(double x) {
    if (is_nan(x) || is_inf(x)) return x;
    if (fabs(x) < 0.5) {
        return (expm1(x) - expm1(-x)) * 0.5;
    }
    double e = exp(fabs(x));
    double r = (e - 1.0 / e) * 0.5;
    if (is_inf(r)) errno = ERANGE;
    return copysign(r, x);
}
double cosh(double x) {
    if (is_nan(x)) return x;
    if (is_inf(x)) return HUGE_VAL;
    double e = exp(fabs(x));
    double r = (e + 1.0 / e) * 0.5;
    if (is_inf(r)) errno = ERANGE;
    return r;
}
double tanh(double x) {
    if (is_nan(x)) return x;
    if (is_inf(x)) return copysign(1.0, x);
    if (fabs(x) < 0.5) {
        double e = expm1(2.0 * x);
        return e / (e + 2.0);
    }
    double e = exp(-2.0 * fabs(x));
    double r = (1.0 - e) / (1.0 + e);
    return copysign(r, x);
}
double asinh(double x) {
    if (is_nan(x) || is_inf(x)) return x;
    double a = fabs(x);
    double r;
    if (a > 268435456.0) r = log(a) + 6.93147180559945309417e-01;
    else r = log1p(a + a * a / (1.0 + sqrt(1.0 + a * a)));
    return copysign(r, x);
}
double acosh(double x) {
    if (is_nan(x)) return x;
    if (x < 1.0) {
        errno = EDOM;
        return NAN;
    }
    if (is_inf(x)) return HUGE_VAL;
    if (x > 268435456.0) return log(x) + 6.93147180559945309417e-01;
    double t = x - 1.0;
    return log1p(t + sqrt(t * (x + 1.0)));
}
double atanh(double x) {
    if (is_nan(x)) return x;
    if (x > 1.0 || x < -1.0) {
        errno = EDOM;
        return NAN;
    }
    if (x == 1.0 || x == -1.0) {
        errno = ERANGE;
        return copysign(HUGE_VAL, x);
    }
    return 0.5 * log1p(2.0 * x / (1.0 - x));
}
double fma(double x, double y, double z) {
    return x * y + z;
}
float acosf(float x) { return (float)acos(x); }
float asinf(float x) { return (float)asin(x); }
float atanf(float x) { return (float)atan(x); }
float atan2f(float y, float x) { return (float)atan2(y, x); }
float cosf(float x) { return (float)cos(x); }
float sinf(float x) { return (float)sin(x); }
float tanf(float x) { return (float)tan(x); }
float acoshf(float x) { return (float)acosh(x); }
float asinhf(float x) { return (float)asinh(x); }
float atanhf(float x) { return (float)atanh(x); }
float coshf(float x) { return (float)cosh(x); }
float sinhf(float x) { return (float)sinh(x); }
float tanhf(float x) { return (float)tanh(x); }
float expf(float x) { return (float)exp(x); }
float exp2f(float x) { return (float)exp2(x); }
float expm1f(float x) { return (float)expm1(x); }
float frexpf(float x, int *exp) {
    double r = frexp(x, exp);
    return (float)r;
}
int ilogbf(float x) { return ilogb(x); }
float ldexpf(float x, int exp) { return (float)ldexp(x, exp); }
float logf(float x) { return (float)log(x); }
float log10f(float x) { return (float)log10(x); }
float log1pf(float x) { return (float)log1p(x); }
float log2f(float x) { return (float)log2(x); }
float logbf(float x) { return (float)logb(x); }
float modff(float x, float *iptr) {
    double i;
    double r = modf(x, &i);
    *iptr = (float)i;
    return (float)r;
}
float scalbnf(float x, int n) { return (float)scalbn(x, n); }
float scalblnf(float x, long n) { return (float)scalbln(x, n); }
float cbrtf(float x) { return (float)cbrt(x); }
float fabsf(float x) { return (float)fabs(x); }
float hypotf(float x, float y) { return (float)hypot(x, y); }
float powf(float x, float y) { return (float)pow(x, y); }
float sqrtf(float x) { return (float)sqrt(x); }
float ceilf(float x) { return (float)ceil(x); }
float floorf(float x) { return (float)floor(x); }
float nearbyintf(float x) { return (float)nearbyint(x); }
float rintf(float x) { return (float)rint(x); }
float roundf(float x) { return (float)round(x); }
long lroundf(float x) { return lround(x); }
long long llroundf(float x) { return llround(x); }
float truncf(float x) { return (float)trunc(x); }
float fmodf(float x, float y) { return (float)fmod(x, y); }
float remainderf(float x, float y) { return (float)remainder(x, y); }
float remquof(float x, float y, int *quo) { return (float)remquo(x, y, quo); }
float copysignf(float x, float y) { return (float)copysign(x, y); }
float nanf(const char *tagp) { return (float)nan(tagp); }
float nextafterf(float x, float y) { return (float)nextafter(x, y); }
float fdimf(float x, float y) { return (float)fdim(x, y); }
float fmaxf(float x, float y) { return (float)fmax(x, y); }
float fminf(float x, float y) { return (float)fmin(x, y); }
float fmaf(float x, float y, float z) { return (float)fma(x, y, z); }
