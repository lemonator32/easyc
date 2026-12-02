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
    X(diag_format_color)                    \
    X(lex_keywords_idents_macros)           \
    X(lex_punctuation_longest_match)        \
    X(lex_numbers)                          \
    X(lex_number_errors)                    \
    X(lex_strings_and_chars)                \
    X(lex_string_errors)                    \
    X(lex_comments_and_positions)           \
    X(lex_unterminated_comment_is_incomplete) \
    X(lex_invalid_utf8)                     \
    X(lex_bom_and_crlf)                     \
    X(lex_respects_memory_limit)            \
    X(parse_type_precedence)                \
    X(parse_expression_precedence)          \
    X(parse_recovers_after_errors)          \
    X(parse_incomplete_input)               \
    X(parse_nesting_limit)                  \
    X(parse_generics_and_shift_split)       \
    X(parse_out_of_memory)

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
