#include <stddef.h>
typedef unsigned __int128 jap_uint128;
typedef __int128 jap_int128;

static jap_uint128 unsigned_divide(jap_uint128 numerator, jap_uint128 denominator,
                                   jap_uint128 *remainder) {
    jap_uint128 quotient = 0;
    jap_uint128 current_remainder = 0;
    if (denominator == 0) {
        if (remainder) *remainder = numerator;
        return ~(jap_uint128)0;
    }
    for (int bit = 127; bit >= 0; bit--) {
        current_remainder = (current_remainder << 1) | ((numerator >> bit) & 1);
        if (current_remainder >= denominator) {
            current_remainder -= denominator;
            quotient |= (jap_uint128)1 << bit;
        }
    }
    if (remainder) *remainder = current_remainder;
    return quotient;
}
jap_uint128 __udivti3(jap_uint128 numerator, jap_uint128 denominator) {
    return unsigned_divide(numerator, denominator, NULL);
}
jap_uint128 __umodti3(jap_uint128 numerator, jap_uint128 denominator) {
    jap_uint128 remainder;
    unsigned_divide(numerator, denominator, &remainder);
    return remainder;
}
jap_int128 __divti3(jap_int128 numerator, jap_int128 denominator) {
    int negative = (numerator < 0) != (denominator < 0);
    jap_uint128 unsigned_numerator = numerator < 0 ? (jap_uint128)-numerator
                                                   : (jap_uint128)numerator;
    jap_uint128 unsigned_denominator = denominator < 0 ? (jap_uint128)-denominator
                                                       : (jap_uint128)denominator;
    jap_uint128 quotient = unsigned_divide(unsigned_numerator, unsigned_denominator, NULL);
    return negative ? -(jap_int128)quotient : (jap_int128)quotient;
}
jap_int128 __modti3(jap_int128 numerator, jap_int128 denominator) {
    jap_uint128 unsigned_numerator = numerator < 0 ? (jap_uint128)-numerator
                                                   : (jap_uint128)numerator;
    jap_uint128 unsigned_denominator = denominator < 0 ? (jap_uint128)-denominator
                                                       : (jap_uint128)denominator;
    jap_uint128 remainder;
    unsigned_divide(unsigned_numerator, unsigned_denominator, &remainder);
    return numerator < 0 ? -(jap_int128)remainder : (jap_int128)remainder;
}
