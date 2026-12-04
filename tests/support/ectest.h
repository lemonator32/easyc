/*
 * ectest.h - minimal test harness shared by the unit and API test binaries.
 */
#ifndef EC_TEST_ECTEST_H
#define EC_TEST_ECTEST_H

#include <stddef.h>

typedef struct ectest_ctx {
    const char *name;
    int         failures;
} ectest_ctx;

typedef void (*ectest_fn)(ectest_ctx *t);

typedef struct ectest_case {
    const char *name;
    ectest_fn   func;
} ectest_case;

void ectest_fail(ectest_ctx *t, const char *file, int line, const char *fmt, ...);
int  ectest_str_eq(ectest_ctx *t, const char *file, int line, const char *a_expr,
                   const char *actual, const char *expected);

/* Runs every case (or those whose name contains argv[1]); returns the exit code. */
int ectest_run(const ectest_case *cases, size_t count, int argc, char **argv);

#define EC_TEST(name) void name(ectest_ctx *t)

#define EC_CHECK(cond)                                                                  \
    do {                                                                                \
        if (!(cond)) ectest_fail(t, __FILE__, __LINE__, "check failed: %s", #cond);     \
    } while (0)

#define EC_CHECK_EQ_U(actual, expected)                                                 \
    do {                                                                                \
        unsigned long long ec_a_ = (unsigned long long)(actual);                        \
        unsigned long long ec_e_ = (unsigned long long)(expected);                      \
        if (ec_a_ != ec_e_)                                                             \
            ectest_fail(t, __FILE__, __LINE__, "%s == %llu, expected %llu", #actual,    \
                        ec_a_, ec_e_);                                                  \
    } while (0)

#define EC_CHECK_EQ_I(actual, expected)                                                 \
    do {                                                                                \
        long long ec_a_ = (long long)(actual);                                          \
        long long ec_e_ = (long long)(expected);                                        \
        if (ec_a_ != ec_e_)                                                             \
            ectest_fail(t, __FILE__, __LINE__, "%s == %lld, expected %lld", #actual,    \
                        ec_a_, ec_e_);                                                  \
    } while (0)

#define EC_CHECK_STR(actual, expected) \
    ectest_str_eq(t, __FILE__, __LINE__, #actual, (actual), (expected))

#endif /* EC_TEST_ECTEST_H */
