#include "ectest.h"
#include "front/lexer.h"

#include <string.h>

typedef struct LexFixture {
    ec_Alloc      A;
    ec_Arena      arena;
    ec_DiagList   diags;
    ec_TokenArray toks;
} LexFixture;

static void lex(LexFixture *f, const char *src) {
    ec_alloc_init(&f->A, NULL, NULL, 0);
    ec_arena_init(&f->arena, &f->A);
    ec_diag_init(&f->diags, &f->A);
    if (ec_lex(&f->A, &f->arena, &f->diags, "t.ec", src, strlen(src), &f->toks) != 0)
        memset(&f->toks, 0, sizeof f->toks);
}

static void done(ectest_ctx *t, LexFixture *f) {
    ec_tokens_free(&f->toks);
    ec_diag_free(&f->diags);
    ec_arena_free(&f->arena);
    EC_CHECK_EQ_U(f->A.used, 0);
}

/* Compare token kinds against a -1-terminated list (EOF implied). */
static void check_kinds(ectest_ctx *t, LexFixture *f, const int *kinds) {
    size_t i = 0;
    for (; kinds[i] >= 0; i++) {
        if (i >= f->toks.count) {
            ectest_fail(t, __FILE__, __LINE__, "only %u tokens", (unsigned)f->toks.count);
            return;
        }
        if (f->toks.items[i].kind != kinds[i]) {
            ectest_fail(t, __FILE__, __LINE__, "token %u is %s, expected %s", (unsigned)i,
                        ec_token_desc(f->toks.items[i].kind), ec_token_desc(kinds[i]));
            return;
        }
    }
    EC_CHECK_EQ_U(f->toks.count, i + 1);
    if (f->toks.count == i + 1) EC_CHECK_EQ_I(f->toks.items[i].kind, EC_TK_EOF);
}

EC_TEST(lex_keywords_idents_macros) {
    LexFixture f;
    static const int want[] = {EC_TK_KW_LET, EC_TK_IDENT, EC_TK_ASSIGN, EC_TK_MACRO,
                               EC_TK_LPAREN, EC_TK_KW_INT, EC_TK_COMMA, EC_TK_IDENT,
                               EC_TK_RPAREN, EC_TK_SEMI, EC_TK_IDENT, EC_TK_NE,
                               EC_TK_IDENT, EC_TK_IDENT, -1};
    lex(&f, "let letter = convert!(int, _x1); a!=b lets");
    check_kinds(t, &f, want);
    EC_CHECK_EQ_U(f.diags.count, 0);
    EC_CHECK_EQ_U(f.toks.items[3].len, 8); /* "convert!" */
    done(t, &f);
}

EC_TEST(lex_punctuation_longest_match) {
    LexFixture f;
    static const int want[] = {EC_TK_SHL_ASSIGN, EC_TK_SHR, EC_TK_GE,   EC_TK_QQ,
                               EC_TK_QDOT,       EC_TK_QUESTION, EC_TK_COLONCOLON, EC_TK_COLON,
                               EC_TK_ARROW,      EC_TK_ANDAND, EC_TK_AMP, EC_TK_PLUSPLUS,
                               EC_TK_PLUS_ASSIGN, -1};
    lex(&f, "<<= >> >= ?? ?. ? :: : -> && & ++ +=");
    check_kinds(t, &f, want);
    done(t, &f);
}

EC_TEST(lex_numbers) {
    LexFixture f;
    lex(&f, "42 0x2A 0b101 1_000 18446744073709551615 3.14 1e-3 2.5E+10 1_0.5");
    EC_CHECK_EQ_U(f.diags.count, 0);
    if (f.toks.count == 10) {
        EC_CHECK_EQ_U(f.toks.items[0].v.i, 42);
        EC_CHECK_EQ_U(f.toks.items[1].v.i, 42);
        EC_CHECK_EQ_U(f.toks.items[2].v.i, 5);
        EC_CHECK_EQ_U(f.toks.items[3].v.i, 1000);
        EC_CHECK(f.toks.items[4].v.i == UINT64_MAX);
        EC_CHECK_EQ_I(f.toks.items[5].kind, EC_TK_FLOAT);
        EC_CHECK_STR(f.toks.items[5].v.str.s, "3.14");
        EC_CHECK_STR(f.toks.items[6].v.str.s, "1e-3");
        EC_CHECK_STR(f.toks.items[7].v.str.s, "2.5E+10");
        EC_CHECK_STR(f.toks.items[8].v.str.s, "10.5");
    } else {
        EC_CHECK_EQ_U(f.toks.count, 10);
    }
    done(t, &f);
}

EC_TEST(lex_number_errors) {
    static const struct {
        const char *src, *msg;
        unsigned    col;
    } cases[] = {
        {"18446744073709551616", "too large", 1},
        {"0x", "no digits", 1},
        {"0b102", "invalid digit '2'", 5},
        {"1__0", "misplaced '_'", 1},
        {"10_", "misplaced '_'", 1},
        {"12abc", "invalid suffix 'abc'", 3},
        {"0xG", "invalid digit 'G'", 3},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        LexFixture f;
        lex(&f, cases[i].src);
        EC_CHECK_EQ_U(f.diags.count, 1);
        if (f.diags.count == 1) {
            if (!strstr(f.diags.items[0].message, cases[i].msg))
                ectest_fail(t, __FILE__, __LINE__, "%s: got '%s'", cases[i].src,
                            f.diags.items[0].message);
            EC_CHECK_EQ_U(f.diags.items[0].col, cases[i].col);
        }
        EC_CHECK_EQ_I(f.toks.items[0].kind, EC_TK_ERROR);
        done(t, &f);
    }
}

EC_TEST(lex_strings_and_chars) {
    LexFixture f;
    lex(&f, "\"a\\n\\t\\\\\\\"\\0\\x41\\u{e9}\\u{1F600}\" 'x' '\\'' '\\u{263A}' '\xC3\xA9'");
    EC_CHECK_EQ_U(f.diags.count, 0);
    if (f.toks.count == 6) {
        const ec_Token *s = &f.toks.items[0];
        static const char want[] = "a\n\t\\\"\0A\xC3\xA9\xF0\x9F\x98\x80";
        EC_CHECK_EQ_I(s->kind, EC_TK_STRING);
        EC_CHECK_EQ_U(s->v.str.n, sizeof want - 1);
        EC_CHECK(memcmp(s->v.str.s, want, sizeof want - 1) == 0);
        EC_CHECK_EQ_U(f.toks.items[1].v.cp, 'x');
        EC_CHECK_EQ_U(f.toks.items[2].v.cp, '\'');
        EC_CHECK_EQ_U(f.toks.items[3].v.cp, 0x263A);
        EC_CHECK_EQ_U(f.toks.items[4].v.cp, 0xE9);
    } else {
        EC_CHECK_EQ_U(f.toks.count, 6);
    }
    done(t, &f);
}

EC_TEST(lex_string_errors) {
    static const struct {
        const char *src, *msg;
    } cases[] = {
        {"\"abc", "unterminated string"},
        {"\"ab\ncd\"", "unterminated string"},
        {"\"\\q\"", "unknown escape sequence '\\q'"},
        {"\"\\x9\"", "two hex digits"},
        {"\"\\xFF\"", "limited to 00-7F"},
        {"\"\\u{110000}\"", "not a valid Unicode"},
        {"\"\\u{D800}\"", "not a valid Unicode"},
        {"\"\\u{}\"", "1 to 6 hex digits"},
        {"\"\\u41\"", "expected '{'"},
        {"''", "empty character"},
        {"'ab'", "exactly one character"},
        {"'a", "unterminated character"},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        LexFixture f;
        lex(&f, cases[i].src);
        if (f.diags.count < 1 || !strstr(f.diags.items[0].message, cases[i].msg))
            ectest_fail(t, __FILE__, __LINE__, "%s: got '%s'", cases[i].src,
                        f.diags.count ? f.diags.items[0].message : "(no error)");
        done(t, &f);
    }
}

EC_TEST(lex_comments_and_positions) {
    LexFixture f;
    lex(&f, "a // line\n/* block\n */ \xC3\xA9 b\n\tc");
    /* the é is an error token; a, b, c keep accurate positions */
    EC_CHECK_EQ_U(f.diags.count, 1);
    if (f.toks.count == 5) {
        EC_CHECK_EQ_U(f.toks.items[0].span.line, 1);
        EC_CHECK_EQ_U(f.toks.items[0].span.col, 1);
        EC_CHECK(f.toks.items[0].flags & EC_TOKF_LINE_START);
        EC_CHECK_EQ_I(f.toks.items[1].kind, EC_TK_ERROR);
        EC_CHECK_EQ_U(f.toks.items[1].span.col, 5);
        EC_CHECK_EQ_U(f.toks.items[2].span.line, 3);
        EC_CHECK_EQ_U(f.toks.items[2].span.col, 7); /* columns count code points */
        EC_CHECK(!(f.toks.items[2].flags & EC_TOKF_LINE_START));
        EC_CHECK_EQ_U(f.toks.items[3].span.line, 4);
        EC_CHECK_EQ_U(f.toks.items[3].span.col, 2);
        EC_CHECK(f.toks.items[3].flags & EC_TOKF_LINE_START);
    } else {
        EC_CHECK_EQ_U(f.toks.count, 5);
    }
    if (f.diags.count) EC_CHECK(strstr(f.diags.items[0].message, "U+00E9") != NULL);
    done(t, &f);
}

EC_TEST(lex_unterminated_comment_is_incomplete) {
    LexFixture f;
    lex(&f, "fn /* never closed");
    EC_CHECK(f.toks.incomplete);
    EC_CHECK_EQ_U(f.diags.count, 1);
    done(t, &f);
}

EC_TEST(lex_invalid_utf8) {
    LexFixture f;
    lex(&f, "let s = \"\xFF\";\n// \xC0\x80 overlong\nlet \xED\xA0\x80;");
    EC_CHECK_EQ_U(f.diags.count, 3);
    if (f.diags.count == 3) {
        EC_CHECK_EQ_U(f.diags.items[0].line, 1);
        EC_CHECK_EQ_U(f.diags.items[0].col, 10);
        EC_CHECK_EQ_U(f.diags.items[1].line, 2);
        EC_CHECK_EQ_U(f.diags.items[2].line, 3);
    }
    done(t, &f);
}

EC_TEST(lex_bom_and_crlf) {
    LexFixture f;
    lex(&f, "\xEF\xBB\xBFlet\r\nx");
    EC_CHECK_EQ_U(f.diags.count, 0);
    if (f.toks.count == 3) {
        EC_CHECK_EQ_U(f.toks.items[0].span.col, 1);
        EC_CHECK_EQ_U(f.toks.items[1].span.line, 2);
        EC_CHECK_EQ_U(f.toks.items[1].span.col, 1);
    }
    done(t, &f);
}

EC_TEST(lex_respects_memory_limit) {
    ec_Alloc A;
    ec_Arena arena;
    ec_DiagList diags;
    ec_TokenArray toks;
    static char src[20000];
    size_t i;
    for (i = 0; i < sizeof src - 1; i += 2) {
        src[i] = 'a';
        src[i + 1] = ' ';
    }
    ec_alloc_init(&A, NULL, NULL, 4096);
    ec_arena_init(&arena, &A);
    ec_diag_init(&diags, &A);
    EC_CHECK_EQ_I(ec_lex(&A, &arena, &diags, "t.ec", src, sizeof src - 1, &toks), -1);
    EC_CHECK(toks.items == NULL);
    ec_diag_free(&diags);
    ec_arena_free(&arena);
    EC_CHECK_EQ_U(A.used, 0);
}
