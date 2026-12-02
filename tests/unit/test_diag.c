#include "core/diag.h"
#include "ectest.h"

#include <string.h>

static ec_Diagnostic make(const char *file, uint32_t line, uint32_t col, uint32_t end_line,
                          uint32_t end_col, const char *msg) {
    ec_Diagnostic d;
    d.severity = EC_SEV_ERROR;
    d.file = file;
    d.line = line;
    d.col = col;
    d.end_line = end_line;
    d.end_col = end_col;
    d.message = msg;
    return d;
}

static const char *fmt(const ec_Diagnostic *d, const char *src, unsigned flags) {
    static char buf[512];
    ec_diag_format(d, src, src ? strlen(src) : 0, flags, buf, sizeof buf);
    return buf;
}

EC_TEST(diag_collects_and_frees) {
    ec_Alloc A;
    ec_DiagList L;

    ec_alloc_init(&A, NULL, NULL, 0);
    ec_diag_init(&L, &A);

    EC_CHECK(ec_diag_add(&L, EC_SEV_ERROR, "a.ec", 3, 7, 0, 0, "bad %s #%d", "thing", 5) == 0);
    EC_CHECK(ec_diag_add(&L, EC_SEV_WARNING, NULL, 0, 0, 0, 0, "careful") == 0);
    EC_CHECK_EQ_U(L.count, 2);
    EC_CHECK_EQ_U(L.error_count, 1);
    EC_CHECK_STR(L.items[0].message, "bad thing #5");
    EC_CHECK_STR(L.items[0].file, "a.ec");
    EC_CHECK(L.items[1].file == NULL);

    ec_diag_clear(&L);
    EC_CHECK_EQ_U(L.count, 0);
    EC_CHECK_EQ_U(L.error_count, 0);
    {
        int i;
        for (i = 0; i < 20; i++) { /* force the array to grow */
            EC_CHECK(ec_diag_add(&L, EC_SEV_NOTE, "x", 1, 1, 0, 0, "n%d", i) == 0);
        }
    }
    EC_CHECK_EQ_U(L.count, 20);
    EC_CHECK_STR(L.items[19].message, "n19");

    ec_diag_free(&L);
    EC_CHECK_EQ_U(A.used, 0);
}

EC_TEST(diag_add_respects_memory_limit) {
    ec_Alloc A;
    ec_DiagList L;

    ec_alloc_init(&A, NULL, NULL, 16);
    ec_diag_init(&L, &A);
    EC_CHECK(ec_diag_add(&L, EC_SEV_ERROR, "f", 1, 1, 0, 0, "x") == -1);
    EC_CHECK_EQ_U(L.count, 0);
    ec_diag_free(&L);
    EC_CHECK_EQ_U(A.used, 0);
}

EC_TEST(diag_format_header_only) {
    ec_Diagnostic d = make("a.ec", 3, 7, 0, 0, "boom");
    EC_CHECK_STR(fmt(&d, NULL, 0), "a.ec:3:7: error: boom\n");

    d = make(NULL, 0, 0, 0, 0, "w");
    d.severity = EC_SEV_WARNING;
    EC_CHECK_STR(fmt(&d, NULL, 0), "<input>: warning: w\n");

    d = make("b.ec", 4, 0, 0, 0, "n");
    d.severity = EC_SEV_NOTE;
    EC_CHECK_STR(fmt(&d, "x\n", 0), "b.ec:4: note: n\n"); /* line past end: no snippet */
}

EC_TEST(diag_format_snippet_range) {
    const char *src = "fn int main() {\nlet value = foo;\n}\n";
    ec_Diagnostic d = make("t.ec", 2, 13, 2, 16, "undefined name 'foo'");
    EC_CHECK_STR(fmt(&d, src, 0),
                 "t.ec:2:13: error: undefined name 'foo'\n"
                 " 2 | let value = foo;\n"
                 "   |             ^~~\n");
    EC_CHECK_STR(fmt(&d, src, EC_FORMAT_NO_SNIPPET), "t.ec:2:13: error: undefined name 'foo'\n");
}

EC_TEST(diag_format_tabs_crlf_and_utf8) {
    ec_Diagnostic d = make("t.ec", 1, 6, 0, 0, "here");
    EC_CHECK_STR(fmt(&d, "\tlet x = 1;\r\n", 0),
                 "t.ec:1:6: error: here\n"
                 " 1 | \tlet x = 1;\n"
                 "   | \t    ^\n");

    /* columns count code points: 'x' is column 13 even though é is two bytes */
    d = make("u.ec", 1, 13, 0, 0, "u");
    EC_CHECK_STR(fmt(&d, "s = \"h\xC3\xA9llo\" x", 0),
                 "u.ec:1:13: error: u\n"
                 " 1 | s = \"h\xC3\xA9llo\" x\n"
                 "   |             ^\n");
}

EC_TEST(diag_format_edge_columns) {
    /* multi-digit line numbers widen the gutter */
    const char *src = "1\n2\n3\n4\n5\n6\n7\n8\n9\nabc;\n";
    ec_Diagnostic d = make("m.ec", 10, 4, 0, 0, "end");
    EC_CHECK_STR(fmt(&d, src, 0),
                 "m.ec:10:4: error: end\n"
                 " 10 | abc;\n"
                 "    |    ^\n");

    /* column one past the end of the line (e.g. missing ';') */
    d = make("m.ec", 10, 5, 0, 0, "expected ';'");
    EC_CHECK_STR(fmt(&d, src, 0),
                 "m.ec:10:5: error: expected ';'\n"
                 " 10 | abc;\n"
                 "    |     ^\n");

    /* multi-line span: underline to the end of the first line */
    d = make("m.ec", 10, 1, 12, 2, "span");
    EC_CHECK_STR(fmt(&d, src, 0),
                 "m.ec:10:1: error: span\n"
                 " 10 | abc;\n"
                 "    | ^~~~\n");
}

EC_TEST(diag_format_truncates_like_snprintf) {
    ec_Diagnostic d = make("a.ec", 1, 2, 0, 0, "boom");
    char small[8];
    size_t n = ec_diag_format(&d, NULL, 0, 0, small, sizeof small);
    EC_CHECK_EQ_U(n, strlen("a.ec:1:2: error: boom\n"));
    EC_CHECK_STR(small, "a.ec:1:");
    EC_CHECK_EQ_U(ec_diag_format(&d, NULL, 0, 0, NULL, 0), n);
}

EC_TEST(diag_format_color) {
    ec_Diagnostic d = make("a.ec", 1, 1, 0, 0, "boom");
    const char *s = fmt(&d, "x", EC_FORMAT_COLOR);
    EC_CHECK(strstr(s, "\x1b[1;31merror:") != NULL);
    EC_CHECK(strstr(s, "\x1b[1;32m^") != NULL);
}
