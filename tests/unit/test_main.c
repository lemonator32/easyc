#include "ectest.h"

#define EC_UNIT_TESTS(X)                    \
    X(alloc_tracks_usage)                   \
    X(alloc_enforces_limit)                 \
    X(alloc_array_overflow_is_refused)      \
    X(alloc_backend_failure)                \
    X(alloc_zero_and_null)                  \
    X(alloc_strdup)                         \
    X(ckd_add_i64)                          \
    X(ckd_sub_i64)                          \
    X(ckd_mul_i64)                          \
    X(ckd_size)                             \
    X(diag_collects_and_frees)              \
    X(diag_add_respects_memory_limit)       \
    X(diag_format_header_only)              \
    X(diag_format_snippet_range)            \
    X(diag_format_tabs_crlf_and_utf8)       \
    X(diag_format_edge_columns)             \
    X(diag_format_truncates_like_snprintf)  \
    X(diag_format_color)

#define X(name) EC_TEST(name);
EC_UNIT_TESTS(X)
#undef X

static const ectest_case cases[] = {
#define X(name) {#name, name},
    EC_UNIT_TESTS(X)
#undef X
};

int main(int argc, char **argv) {
    return ectest_run(cases, sizeof cases / sizeof cases[0], argc, argv);
}
