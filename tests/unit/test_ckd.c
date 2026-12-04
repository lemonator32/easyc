#include "core/ckd.h"
#include "ectest.h"

#include <stdint.h>

/* Every case runs through both the dispatching wrapper (builtins on GCC/Clang)
 * and the portable fallback, so the fallback is exercised on every platform. */

#define CHECK_I64(op, a, b, want_ovf, want)                                    \
    do {                                                                       \
        int64_t r1 = 0, r2 = 0;                                                \
        bool ovf_ = (want_ovf); /* variable avoids MSVC C4127 */               \
        EC_CHECK(ec_ckd_##op##_i64(&r1, (a), (b)) == ovf_);                    \
        EC_CHECK(ec_ckd_##op##_i64_portable(&r2, (a), (b)) == ovf_);           \
        if (!ovf_) {                                                           \
            EC_CHECK_EQ_I(r1, (want));                                         \
            EC_CHECK_EQ_I(r2, (want));                                         \
        }                                                                      \
        EC_CHECK_EQ_I(r1, r2);                                                 \
    } while (0)

EC_TEST(ckd_add_i64) {
    CHECK_I64(add, 1, 2, false, 3);
    CHECK_I64(add, INT64_MAX, 0, false, INT64_MAX);
    CHECK_I64(add, INT64_MAX, 1, true, 0);
    CHECK_I64(add, INT64_MIN, -1, true, 0);
    CHECK_I64(add, INT64_MIN, INT64_MAX, false, -1);
    CHECK_I64(add, -5, 5, false, 0);
}

EC_TEST(ckd_sub_i64) {
    CHECK_I64(sub, 5, 7, false, -2);
    CHECK_I64(sub, INT64_MIN, 1, true, 0);
    CHECK_I64(sub, INT64_MAX, -1, true, 0);
    CHECK_I64(sub, 0, INT64_MIN, true, 0);
    CHECK_I64(sub, -1, INT64_MIN, false, INT64_MAX);
}

EC_TEST(ckd_mul_i64) {
    CHECK_I64(mul, 6, 7, false, 42);
    CHECK_I64(mul, 0, INT64_MIN, false, 0);
    CHECK_I64(mul, INT64_MIN, 0, false, 0);
    CHECK_I64(mul, -1, INT64_MIN, true, 0);
    CHECK_I64(mul, INT64_MIN, -1, true, 0);
    CHECK_I64(mul, INT64_MAX, 2, true, 0);
    CHECK_I64(mul, INT64_MAX, -1, false, -INT64_MAX);
    CHECK_I64(mul, (int64_t)1 << 31, (int64_t)1 << 31, false, (int64_t)1 << 62);
    CHECK_I64(mul, (int64_t)1 << 32, (int64_t)1 << 31, true, 0);
    CHECK_I64(mul, -((int64_t)1 << 32), (int64_t)1 << 31, false, INT64_MIN);
    CHECK_I64(mul, -3, -4, false, 12);
}

EC_TEST(ckd_size) {
    size_t r = 0;
    EC_CHECK(!ec_ckd_add_size(&r, 1, 2));
    EC_CHECK_EQ_U(r, 3);
    EC_CHECK(ec_ckd_add_size(&r, SIZE_MAX, 1));
    EC_CHECK(ec_ckd_add_size_portable(&r, SIZE_MAX, 1));
    EC_CHECK(!ec_ckd_add_size_portable(&r, SIZE_MAX - 1, 1));

    EC_CHECK(!ec_ckd_mul_size(&r, 0, SIZE_MAX));
    EC_CHECK(ec_ckd_mul_size(&r, SIZE_MAX / 2 + 1, 2));
    EC_CHECK(ec_ckd_mul_size_portable(&r, SIZE_MAX / 2 + 1, 2));
    EC_CHECK(!ec_ckd_mul_size_portable(&r, SIZE_MAX / 3, 3));
    EC_CHECK_EQ_U(r, SIZE_MAX / 3 * 3);
}
