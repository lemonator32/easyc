#include "front/ast.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct KindInfo {
    const char *name;
    const char *slot[6]; /* a, b, c, d, list, list2 */
} KindInfo;

static const KindInfo kinds[] = {
#define EC_NK_INFO(k, name, a, b, c, d, l, l2) {name, {a, b, c, d, l, l2}},
    EC_NODE_LIST(EC_NK_INFO)
#undef EC_NK_INFO
};

ec_Node *ec_node_new(ec_Arena *ar, int kind) {
    ec_Node *n = (ec_Node *)ec_arena_alloc(ar, sizeof *n);
    if (n) n->kind = (uint16_t)kind;
    return n;
}

const char *ec_node_kind_name(int kind) {
    if (kind < 0 || kind >= EC_NK__COUNT) return "?";
    return kinds[kind].name;
}

/* ---- dumper --------------------------------------------------------------- */

typedef struct Dump {
    ec_WriteFn      out;
    void           *ud;
    const ec_Token *tokens;
    const char     *src;
    int             spans;
    char            buf[512];
    size_t          len;
} Dump;

static void flush(Dump *D) {
    if (D->len && D->out) D->out(D->ud, D->buf, D->len);
    D->len = 0;
}

static void put(Dump *D, const char *s, size_t n) {
    while (n) {
        size_t room = sizeof D->buf - D->len, k = n < room ? n : room;
        memcpy(D->buf + D->len, s, k);
        D->len += k;
        s += k;
        n -= k;
        if (D->len == sizeof D->buf) flush(D);
    }
}

static void puts_(Dump *D, const char *s) {
    put(D, s, strlen(s));
}

static void printf_(Dump *D, const char *fmt, ...) {
    char tmp[128];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n > 0) put(D, tmp, (size_t)n < sizeof tmp ? (size_t)n : sizeof tmp - 1);
}

static void indent(Dump *D, int depth) {
    int i;
    for (i = 0; i < depth; i++) put(D, "  ", 2);
}

static void put_quoted(Dump *D, const char *s, size_t n) {
    size_t i;
    put(D, "\"", 1);
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') {
            char e[2];
            e[0] = '\\';
            e[1] = (char)c;
            put(D, e, 2);
        } else if (c == '\n') {
            puts_(D, "\\n");
        } else if (c == '\t') {
            puts_(D, "\\t");
        } else if (c == '\r') {
            puts_(D, "\\r");
        } else if (c < 0x20 || c >= 0x7F) { /* keep dumps ASCII-only */
            printf_(D, "\\x%02X", (unsigned)c);
        } else {
            put(D, (const char *)&s[i], 1);
        }
    }
    put(D, "\"", 1);
}

static const char *strip_quotes(const char *desc, size_t *n) {
    size_t len = strlen(desc);
    if (len >= 2 && desc[0] == '\'' && desc[len - 1] == '\'') {
        *n = len - 2;
        return desc + 1;
    }
    *n = len;
    return desc;
}

static void put_op(Dump *D, int tok) {
    size_t n;
    const char *s = strip_quotes(ec_token_desc(tok), &n);
    put(D, " ", 1);
    put(D, s, n);
}

static void put_tokens(Dump *D, uint32_t first, uint32_t end) {
    if (!D->tokens || !D->src) {
        printf_(D, " <%u tokens>", (unsigned)(end - first));
        return;
    }
    put(D, " ", 1);
    if (end <= first) {
        puts_(D, "\"\"");
        return;
    }
    {
        const ec_Token *a = &D->tokens[first], *b = &D->tokens[end - 1];
        put_quoted(D, D->src + a->off, (size_t)(b->off + b->len - a->off));
    }
}

static void header(Dump *D, const ec_Node *n) {
    static const char *const recv[] = {"", "self", "const self", "*self", "*const self"};
    static const char *const using_kinds[] = {"name", "namespace", "enum", "struct", "alias"};
    static const char *const mparam[] = {"expr", "type", "ident", "block"};

    puts_(D, ec_node_kind_name(n->kind));

    switch (n->kind) {
    case EC_NK_TYPE_BUILTIN:
    case EC_NK_UNARY:
    case EC_NK_POSTFIX:
    case EC_NK_BINARY:
    case EC_NK_ASSIGN: put_op(D, n->op); break;
    case EC_NK_INT: printf_(D, " %llu", (unsigned long long)n->lit.i); break;
    case EC_NK_FLOAT: put(D, " ", 1); put(D, n->lit.str.s, n->lit.str.n); break;
    case EC_NK_CHAR:
        if (n->lit.cp >= 0x20 && n->lit.cp < 0x7F && n->lit.cp != '\'' && n->lit.cp != '\\')
            printf_(D, " '%c'", (char)n->lit.cp);
        else printf_(D, " U+%04X", (unsigned)n->lit.cp);
        break;
    case EC_NK_STRING:
    case EC_NK_REQUIRE:
    case EC_NK_INCLUDE: put(D, " ", 1); put_quoted(D, n->lit.str.s, n->lit.str.n); break;
    case EC_NK_BOOL: puts_(D, n->lit.i ? " true" : " false"); break;
    case EC_NK_PARAM: if (n->op) { put(D, " ", 1); puts_(D, recv[n->op]); } break;
    case EC_NK_USING: put(D, " ", 1); puts_(D, using_kinds[n->op]); break;
    case EC_NK_MACRO_PARAM: put(D, " ", 1); puts_(D, mparam[n->op]); break;
    default: break;
    }

    if (n->name.s) {
        put(D, " ", 1);
        put(D, n->name.s, n->name.n);
    }
    if (n->kind == EC_NK_MACRO_ARG || n->kind == EC_NK_DEFINE)
        put_tokens(D, n->lit.toks.first, n->lit.toks.end);

    if (n->flags & EC_NF_EXPORT) puts_(D, " export");
    if (n->flags & EC_NF_CONST) puts_(D, " const");
    if (n->flags & EC_NF_OPTIONAL) puts_(D, " optional");
    if (n->flags & EC_NF_LEADING) puts_(D, " leading");
    if (n->flags & EC_NF_PAREN) puts_(D, " paren");
    if (n->flags & EC_NF_TURBOFISH) puts_(D, " turbofish");

    if (D->spans)
        printf_(D, " @%u:%u-%u:%u", (unsigned)n->span.line, (unsigned)n->span.col,
                (unsigned)n->span.end_line, (unsigned)n->span.end_col);
}

static void dump_node(Dump *D, const ec_Node *n, int depth, const char *label);

static void dump_list(Dump *D, const ec_NodeList *l, int depth, const char *label) {
    uint32_t i;
    if (!l->count) return;
    if (*label) {
        indent(D, depth);
        puts_(D, label);
        puts_(D, ":\n");
        depth++;
    }
    for (i = 0; i < l->count; i++) dump_node(D, l->items[i], depth, "");
}

static void dump_node(Dump *D, const ec_Node *n, int depth, const char *label) {
    const KindInfo *k;
    const ec_Node *slots[4];
    int i;

    indent(D, depth);
    if (*label) {
        puts_(D, label);
        puts_(D, ": ");
    }
    if (!n) {
        puts_(D, "<error>\n");
        return;
    }
    header(D, n);
    put(D, "\n", 1);

    k = &kinds[n->kind];
    slots[0] = n->a;
    slots[1] = n->b;
    slots[2] = n->c;
    slots[3] = n->d;
    for (i = 0; i < 4; i++) {
        if (k->slot[i] && slots[i]) dump_node(D, slots[i], depth + 1, k->slot[i]);
    }
    if (k->slot[4]) dump_list(D, &n->list, depth + 1, k->slot[4]);
    if (k->slot[5]) dump_list(D, &n->list2, depth + 1, k->slot[5]);
}

void ec_ast_dump(const ec_Node *root, const ec_Token *tokens, const char *src, int spans,
                 ec_WriteFn out, void *ud) {
    Dump D;
    D.out = out;
    D.ud = ud;
    D.tokens = tokens;
    D.src = src;
    D.spans = spans;
    D.len = 0;
    dump_node(&D, root, 0, "");
    flush(&D);
}
