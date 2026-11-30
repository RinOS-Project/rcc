/* SPDX-License-Identifier: MIT */
/* Predicate-only overflow builtins: __builtin_{add,sub,mul}_overflow_p.
 *
 * The third operand contributes only its integer type (its precision and
 * signedness define the exact result range); its value is never read, but
 * any side effects of evaluating it occur exactly once.  The file is plain C
 * with no headers and is also compiled as C++ (rcc++) so both frontends and
 * both IA-32/x86_64 codegen paths are exercised.
 */

static int ovp_failures;
static int ovp_third_effects;

#define OVP_EXPECT(condition) \
    do { if (!(condition)) { ovp_failures++; } } while (0)

static int ovp_third_operand(void) {
    ovp_third_effects++;
    return 0;
}

struct OvpBits {
    int signed_field : 4;
    unsigned unsigned_field : 3;
};

/* Constant-expression folding path: each initializer must be an integer
 * constant expression, so the predicate's value is required at translation
 * time.  A wrong result makes an array size invalid. */
static char ovp_ice_int_max_plus_one[
    __builtin_add_overflow_p(2147483647, 1, (int)0) == 1 ? 1 : -1];
static char ovp_ice_long_no_overflow[
    __builtin_add_overflow_p(2147483647, 1, (long long)0) == 0 ? 1 : -1];
static char ovp_ice_unsigned_sub[
    __builtin_sub_overflow_p(0u, 1u, (unsigned int)0) == 1 ? 1 : -1];
static char ovp_ice_mul_min_neg_one[
    __builtin_mul_overflow_p(-2147483647 - 1, -1, (int)0) == 1 ? 1 : -1];

#ifndef __cplusplus
_Static_assert(__builtin_add_overflow_p(2147483647, 1, (int)0) == 1,
               "int add overflow predicate is a constant expression");
_Static_assert(__builtin_mul_overflow_p(-2147483647 - 1, -1, (int)0) == 1,
               "int mul overflow predicate folds negative operands");
#endif

int main(void) {
    struct OvpBits bits;
    unsigned int unsigned_value = 0xffffffffu;
    int signed_value = -1;
    int predicate;

    /* Signed int boundaries, including the MIN * -1 corner. */
    OVP_EXPECT(__builtin_add_overflow_p(2147483647, 1, (int)0) == 1);
    OVP_EXPECT(__builtin_add_overflow_p(2147483647, 0, (int)0) == 0);
    OVP_EXPECT(__builtin_add_overflow_p(-2147483647 - 1, -1, (int)0) == 1);
    OVP_EXPECT(__builtin_sub_overflow_p(-2147483647 - 1, 1, (int)0) == 1);
    OVP_EXPECT(__builtin_sub_overflow_p(-2147483647 - 1, 0, (int)0) == 0);
    OVP_EXPECT(__builtin_mul_overflow_p(-2147483647 - 1, -1, (int)0) == 1);
    OVP_EXPECT(__builtin_mul_overflow_p(2147483647, -1, (int)0) == 0);
    OVP_EXPECT(__builtin_mul_overflow_p(46341, 46341, (int)0) == 1);
    OVP_EXPECT(__builtin_mul_overflow_p(46340, 46340, (int)0) == 0);

    /* Unsigned boundaries: a negative exact result always overflows. */
    OVP_EXPECT(__builtin_sub_overflow_p(0u, 1u, (unsigned int)0) == 1);
    OVP_EXPECT(__builtin_add_overflow_p(0xffffffffu, 1u, (unsigned int)0) == 1);
    OVP_EXPECT(__builtin_add_overflow_p(0xfffffffeu, 1u, (unsigned int)0) == 0);
    OVP_EXPECT(__builtin_mul_overflow_p(65536u, 65536u, (unsigned int)0) == 1);
    OVP_EXPECT(__builtin_mul_overflow_p(65535u, 65537u, (unsigned int)0) == 0);

    /* 64-bit operands and results. */
    OVP_EXPECT(__builtin_add_overflow_p(9223372036854775807LL, 1LL,
                                        (long long)0) == 1);
    OVP_EXPECT(__builtin_sub_overflow_p(
        0ULL, 1ULL, (unsigned long long)0) == 1);
    OVP_EXPECT(__builtin_mul_overflow_p(4294967296LL, 4294967296LL,
                                        (long long)0) == 1);
    OVP_EXPECT(__builtin_mul_overflow_p(4294967295LL, 4294967297LL,
                                        (long long)0) == 1);

    /* The result type comes from the third operand, not from the operands. */
    OVP_EXPECT(__builtin_add_overflow_p(2147483647, 1, (long long)0) == 0);
    OVP_EXPECT(__builtin_add_overflow_p(2147483647, 1, (int)0) == 1);
    OVP_EXPECT(__builtin_add_overflow_p(127, 1, (signed char)0) == 1);
    OVP_EXPECT(__builtin_add_overflow_p(255, 0, (unsigned char)0) == 0);
    OVP_EXPECT(__builtin_add_overflow_p(255, 1, (unsigned char)0) == 1);
    OVP_EXPECT(__builtin_sub_overflow_p(-1, 0, (unsigned short)0) == 1);

    /* Operands keep their own signedness in the exact result. */
    OVP_EXPECT(__builtin_add_overflow_p(-1, 1u, (int)0) == 0);
    OVP_EXPECT(__builtin_sub_overflow_p(0u, 1, (unsigned int)0) == 1);
    OVP_EXPECT(__builtin_mul_overflow_p(-1, 4294967295u,
                                        (long long)0) == 0);

    /* Bit-field third operand: precision is the field width. */
    bits.signed_field = 0;
    bits.unsigned_field = 0;
    OVP_EXPECT(__builtin_add_overflow_p(7, 1, bits.signed_field) == 1);
    OVP_EXPECT(__builtin_add_overflow_p(3, 3, bits.signed_field) == 0);
    OVP_EXPECT(__builtin_add_overflow_p(-8, -1, bits.signed_field) == 1);
    OVP_EXPECT(__builtin_add_overflow_p(4, 3, bits.unsigned_field) == 0);
    OVP_EXPECT(__builtin_add_overflow_p(4, 4, bits.unsigned_field) == 1);

    /* The value of the third operand is ignored, so stored garbage does not
     * change the predicate; a non-volatile lvalue is not modified either. */
    bits.signed_field = -1;
    bits.unsigned_field = 7;
    OVP_EXPECT(__builtin_add_overflow_p(3, 3, bits.signed_field) == 0);
    OVP_EXPECT(__builtin_add_overflow_p(4, 3, bits.unsigned_field) == 0);
    OVP_EXPECT(bits.signed_field == -1);
    OVP_EXPECT(bits.unsigned_field == 7);
    OVP_EXPECT(__builtin_sub_overflow_p(0, 1, unsigned_value) == 1);
    OVP_EXPECT(__builtin_add_overflow_p(1, 1, signed_value) == 0);
    OVP_EXPECT(unsigned_value == 0xffffffffu);
    OVP_EXPECT(signed_value == -1);

    /* Use as a condition and in a conditional expression. */
    predicate = __builtin_mul_overflow_p(65536, 65536, (long long)0)
        ? 10 : 20;
    OVP_EXPECT(predicate == 20);
    if (__builtin_add_overflow_p(2147483647, 1, (int)0)) {
        OVP_EXPECT(1);
    } else {
        ovp_failures++;
    }

    /* The third operand's side effects occur exactly once. */
    ovp_third_effects = 0;
    OVP_EXPECT(__builtin_add_overflow_p(1, 1, ovp_third_operand()) == 0);
    OVP_EXPECT(ovp_third_effects == 1);
    OVP_EXPECT(__builtin_add_overflow_p(2147483647, 1,
                                        ovp_third_operand()) == 1);
    OVP_EXPECT(ovp_third_effects == 2);

    return ovp_failures;
}
