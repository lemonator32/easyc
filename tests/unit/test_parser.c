#include "ectest.h"
#include "front/parser.h"

#include <stdlib.h>
#include <string.h>

typedef struct Sink {
    char   buf[4096];
    size_t len;
} Sink;

static void sink_write(void *ud, const char *data, size_t len) {
    Sink *s = (Sink *)ud;
    size_t room = sizeof s->buf - 1 - s->len;
    if (len > room) len = room;
    memcpy(s->buf + s->len, data, len);
    s->len += len;
    s->buf[s->len] = '\0';
}

typedef struct ParseFixture {
    ec_Alloc       A;
    ec_Arena       arena;
    ec_DiagList    diags;
    ec_TokenArray  toks;
    ec_ParseResult r;
    Sink           dump;
} ParseFixture;

static void parse(ParseFixture *f, const char *src, size_t limit) {
    memset(f, 0, sizeof *f);
    ec_alloc_init(&f->A, NULL, NULL, limit);
    ec_arena_init(&f->arena, &f->A);
    ec_diag_init(&f->diags, &f->A);
    if (ec_lex(&f->A, &f->arena, &f->diags, "t.ec", src, strlen(src), &f->toks) != 0) {
        f->r.oom = 1;
        return;
    }
    f->r = ec_parse(&f->A, &f->arena, &f->diags, "t.ec", src, &f->toks);
    if (f->r.module) ec_ast_dump(f->r.module, f->toks.items, src, 0, sink_write, &f->dump);
}

static void done(ectest_ctx *t, ParseFixture *f) {
    ec_tokens_free(&f->toks);
    ec_diag_free(&f->diags);
    ec_arena_free(&f->arena);
    EC_CHECK_EQ_U(f->A.used, 0);
}

static void check_errors(ectest_ctx *t, ParseFixture *f, const char *const *msgs, size_t n) {
    size_t i;
    if (f->diags.count != n) {
        ectest_fail(t, __FILE__, __LINE__, "%u errors, expected %u", (unsigned)f->diags.count,
                    (unsigned)n);
        for (i = 0; i < f->diags.count; i++)
            ectest_fail(t, __FILE__, __LINE__, "  %u:%u %s", (unsigned)f->diags.items[i].line,
                        (unsigned)f->diags.items[i].col, f->diags.items[i].message);
        return;
    }
    for (i = 0; i < n; i++) {
        if (!strstr(f->diags.items[i].message, msgs[i]))
            ectest_fail(t, __FILE__, __LINE__, "error %u: '%s' does not contain '%s'",
                        (unsigned)i, f->diags.items[i].message, msgs[i]);
    }
}

EC_TEST(parse_type_precedence) {
    ParseFixture f;
    parse(&f, "let *int[] a; let (*int)[] b; let *int? c; let *(int?) d;", 0);
    EC_CHECK_EQ_U(f.diags.count, 0);
    EC_CHECK_STR(f.dump.buf,
                 "Module\n"
                 "  Let a\n"
                 "    type: TypePtr\n"
                 "      TypeArray\n"
                 "        elem: TypeBuiltin int\n"
                 "  Let b\n"
                 "    type: TypeArray\n"
                 "      elem: TypePtr\n"
                 "        TypeBuiltin int\n"
                 "  Let c\n"
                 "    type: TypeNullable\n"
                 "      TypePtr\n"
                 "        TypeBuiltin int\n"
                 "  Let d\n"
                 "    type: TypePtr\n"
                 "      TypeNullable\n"
                 "        TypeBuiltin int\n");
    done(t, &f);
}

EC_TEST(parse_expression_precedence) {
    ParseFixture f;
    parse(&f, "fn f() { x = a ?? b ?? c || d && e == f + g * -h; }", 0);
    EC_CHECK_EQ_U(f.diags.count, 0);
    EC_CHECK_STR(f.dump.buf,
                 "Module\n"
                 "  FnDecl f\n"
                 "    body: Block\n"
                 "      ExprStmt\n"
                 "        Assign =\n"
                 "          Path\n"
                 "            Segment x\n"
                 "          Binary ??\n"
                 "            Path\n"
                 "              Segment a\n"
                 "            Binary ??\n"
                 "              Path\n"
                 "                Segment b\n"
                 "              Binary ||\n"
                 "                Path\n"
                 "                  Segment c\n"
                 "                Binary &&\n"
                 "                  Path\n"
                 "                    Segment d\n"
                 "                  Binary ==\n"
                 "                    Path\n"
                 "                      Segment e\n"
                 "                    Binary +\n"
                 "                      Path\n"
                 "                        Segment f\n"
                 "                      Binary *\n"
                 "                        Path\n"
                 "                          Segment g\n"
                 "                        Unary -\n"
                 "                          Path\n"
                 "                            Segment h\n");
    done(t, &f);
}

EC_TEST(parse_recovers_after_errors) {
    static const char *const want[] = {
        "expected an expression, found ';'",
        "expected ';' after the expression, found 'y'",
        "expected a declaration (statements belong inside 'fn main()')",
    };
    ParseFixture f;
    parse(&f,
          "fn a() {\n"
          "    let x = ;\n"
          "    foo() y;\n"
          "    let ok = 1;\n"
          "}\n"
          "print(1);\n"
          "fn b() { return 2; }\n",
          0);
    check_errors(t, &f, want, 3);
    EC_CHECK(!f.r.incomplete);
    /* both functions survive, and a's last statement was still parsed */
    EC_CHECK(strstr(f.dump.buf, "FnDecl a") != NULL);
    EC_CHECK(strstr(f.dump.buf, "Let ok") != NULL);
    EC_CHECK(strstr(f.dump.buf, "FnDecl b") != NULL);
    done(t, &f);
}

EC_TEST(parse_incomplete_input) {
    static const char *const srcs[] = {
        "fn main() {",
        "fn main() { if (x) {",
        "fn main() { let x = (1 +",
        "struct S { int a;",
        "fn main() { foo(1, 2",
        "fn main() { return 1",
    };
    size_t i;
    for (i = 0; i < sizeof srcs / sizeof srcs[0]; i++) {
        ParseFixture f;
        parse(&f, srcs[i], 0);
        if (!f.r.incomplete) ectest_fail(t, __FILE__, __LINE__, "not incomplete: %s", srcs[i]);
        /* one error at end of input, not one per unclosed bracket */
        if (f.diags.count != 1)
            ectest_fail(t, __FILE__, __LINE__, "%u errors for: %s", (unsigned)f.diags.count,
                        srcs[i]);
        done(t, &f);
    }
}

EC_TEST(parse_nesting_limit) {
    ParseFixture f;
    char *src = (char *)malloc(4096);
    size_t i, n = 0;
    if (!src) return;
    memcpy(src, "let x = ", 8);
    n = 8;
    for (i = 0; i < 1000; i++) src[n++] = '(';
    src[n++] = '1';
    for (i = 0; i < 1000; i++) src[n++] = ')';
    src[n++] = ';';
    src[n] = '\0';
    parse(&f, src, 0);
    EC_CHECK(f.diags.count >= 1);
    if (f.diags.count) EC_CHECK(strstr(f.diags.items[0].message, "nesting is too deep") != NULL);
    done(t, &f);
    free(src);
}

EC_TEST(parse_generics_and_shift_split) {
    ParseFixture f;
    parse(&f,
          "let Pair<int, list<int>> p;\n"
          "let m = max::<double>(1.0, 2.5);\n"
          "let q = a >> b;\n",
          0);
    EC_CHECK_EQ_U(f.diags.count, 0);
    EC_CHECK(strstr(f.dump.buf,
                    "  Let p\n"
                    "    type: TypePath\n"
                    "      Segment Pair\n"
                    "        args:\n"
                    "          TypeBuiltin int\n"
                    "          TypePath\n"
                    "            Segment list\n"
                    "              args:\n"
                    "                TypeBuiltin int\n") != NULL);
    EC_CHECK(strstr(f.dump.buf, "Segment max turbofish\n") != NULL);
    EC_CHECK(strstr(f.dump.buf, "Binary >>\n") != NULL);
    done(t, &f);
}

EC_TEST(parse_out_of_memory) {
    /* Every limit from tiny to comfortable must fail cleanly or succeed. */
    static const char src[] =
        "struct P { int x; int y; }\n"
        "fn int main() { let P p = P{ .x = 1, .y = 2 }; return p.x + p.y; }\n";
    size_t limit;
    for (limit = 0; limit < 40000; limit += 997) {
        ParseFixture f;
        parse(&f, src, limit + 64);
        if (!f.r.oom) {
            EC_CHECK(f.r.module != NULL);
            EC_CHECK_EQ_U(f.diags.count, 0);
        }
        done(t, &f);
    }
}
