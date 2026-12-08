/*
 * test_host.c - milestone 4 embedding: host types (plain-data structs,
 * handles, resources), host declarations, script callbacks, references,
 * yield/resume and custom allocators. Uses easyc.h only.
 */
#include "easyc.h"
#include "ectest.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- helpers --------------------------------------------------------------- */

typedef struct Sink {
    char   buf[2048];
    size_t len;
} Sink;

static void sink_write(void *ud, const char *data, size_t len) {
    Sink *s = (Sink *)ud;
    if (len > sizeof s->buf - 1 - s->len) len = sizeof s->buf - 1 - s->len;
    memcpy(s->buf + s->len, data, len);
    s->len += len;
    s->buf[s->len] = '\0';
}

static ec_State *new_state(Sink *out, uint64_t limit, ec_LimitMode mode) {
    ec_Config cfg;
    ec_config_init(&cfg);
    memset(out, 0, sizeof *out);
    cfg.out = sink_write;
    cfg.err = sink_write;
    cfg.io_ud = out;
    cfg.instruction_limit = limit;
    cfg.limit_mode = mode;
    return ec_new(&cfg);
}

static int has_diag(const ec_State *S, const char *needle) {
    size_t n = 0, i;
    const ec_Diagnostic *d = ec_diagnostics(S, &n);
    for (i = 0; i < n; i++)
        if (strstr(d[i].message, needle)) return 1;
    return 0;
}

static void dump_diags(const ec_State *S) {
    size_t n = 0, i;
    const ec_Diagnostic *d = ec_diagnostics(S, &n);
    for (i = 0; i < n; i++)
        fprintf(stderr, "    diag: %s:%u:%u: %s\n", d[i].file ? d[i].file : "?", d[i].line,
                d[i].col, d[i].message);
}

static ec_Module *load(ectest_ctx *t, ec_State *S, const char *name, const char *src) {
    ec_Module *m = NULL;
    ec_Status st = ec_load(S, name, src, strlen(src), &m);
    EC_CHECK_EQ_I(st, EC_OK);
    if (st != EC_OK) dump_diags(S);
    return m;
}

/* ---- plain-data structs ------------------------------------------------------ */

typedef struct Vec2 {
    float x, y;
} Vec2;

static const ec_TypeDesc vec2_desc = {EC_KIND_STRUCT, "Vec2", "float x; float y;", sizeof(Vec2),
                                      NULL, NULL};

static ec_Status nat_vadd(ec_State *S, void *ud) {
    Vec2 a, b, r;
    (void)ud;
    if (ec_to_struct(S, 0, "Vec2", &a) != EC_OK || ec_to_struct(S, 1, "Vec2", &b) != EC_OK)
        return ec_throw(S, 1, "bad Vec2");
    r.x = a.x + b.x;
    r.y = a.y + b.y;
    return ec_push_struct(S, "Vec2", &r);
}

static ec_Status nat_vscale(ec_State *S, void *ud) {
    Vec2 v;
    (void)ud;
    if (ec_type_of(S, 0) != EC_TYPE_POINTER) return ec_throw(S, 1, "not a pointer");
    if (ec_to_struct(S, 0, "Vec2", &v) != EC_OK) return ec_throw(S, 2, "NULL Vec2");
    v.x *= (float)ec_to_double(S, 1);
    v.y *= (float)ec_to_double(S, 1);
    return ec_store_struct(S, 0, "Vec2", &v) == EC_OK ? EC_OK : ec_throw(S, 3, "store failed");
}

static ec_Status nat_vlen2(ec_State *S, void *ud) {
    Vec2 v;
    (void)ud;
    if (ec_to_struct(S, 0, "Vec2", &v) != EC_OK) return ec_throw(S, 2, "NULL Vec2");
    /* a pointer to const cannot be written through */
    if (ec_store_struct(S, 0, "Vec2", &v) != EC_ERR_ARG) return ec_throw(S, 4, "stored to const");
    return ec_push_double(S, (double)(v.x * v.x + v.y * v.y));
}

EC_TEST(host_struct_values_and_pointers) {
    const char *src =
        "Vec2 g = {.x = 1, .y = 2};\n"
        "export Vec2 twice(Vec2 v) { return vadd(v, v); }\n"
        "export float sum(const Vec2 *v) { return v->x + v->y; }\n"
        "int main() {\n"
        "    Vec2 a = {.x = 1.5, .y = -2};\n"
        "    Vec2 b = vadd(a, Vec2{.x = 0.5, .y = 1});\n"
        "    print(\"%.1f %.1f\", b.x, b.y);\n"
        "    vscale(&b, 3);\n"
        "    print(\"%.1f %.1f %.1f\", b.x, b.y, vlen2(&b));\n"
        "    Vec2 arr[] = new Vec2[2];\n"
        "    vscale(&arr[1], 2);\n"
        "    vscale(&g, 10);\n"
        "    print(\"%.1f %.1f\", g.x, g.y);\n"
        "    Vec2 *none = NULL;\n"
        "    try { vscale(none, 1); } catch (error e) { print(\"%s %d\", e.message, e.code); }\n"
        "    return 0;\n"
        "}\n";
    Sink out;
    ec_State *S = new_state(&out, 0, EC_LIMIT_ERROR);
    ec_Module *m;
    Vec2 v = {3, 4}, r;
    int code = -1;
    if (!S) return;
    EC_CHECK_EQ_I(ec_register_type(S, &vec2_desc), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "Vec2 vadd(Vec2 a, Vec2 b)", nat_vadd, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "void vscale(Vec2 *v, double k)", nat_vscale, NULL),
                  EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "double vlen2(const Vec2 *v)", nat_vlen2, NULL), EC_OK);
    m = load(t, S, "vec.ec", src);
    if (!m) goto done;
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 0);
    EC_CHECK_STR(out.buf, "2.0 -1.0\n6.0 -3.0 45.0\n10.0 20.0\nNULL Vec2 2\n");

    /* structs cross ec_call both ways */
    EC_CHECK_EQ_I(ec_push_struct(S, "Vec2", &v), EC_OK);
    EC_CHECK_EQ_I(ec_type_of(S, -1), EC_TYPE_STRUCT);
    EC_CHECK_EQ_I(ec_call(S, m, "twice", 1), EC_OK);
    EC_CHECK_EQ_I(ec_type_of(S, -1), EC_TYPE_STRUCT);
    EC_CHECK_EQ_I(ec_to_struct(S, -1, "Vec2", &r), EC_OK);
    EC_CHECK(r.x == 6 && r.y == 8);
    EC_CHECK_EQ_I(ec_to_struct(S, -1, "Nope", &r), EC_ERR_ARG);
    ec_pop(S, 1);
    /* a struct value is not a pointer */
    EC_CHECK_EQ_I(ec_push_struct(S, "Vec2", &v), EC_OK);
    EC_CHECK_EQ_I(ec_call(S, m, "sum", 1), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "argument 1 of 'sum' must be 'const Vec2 *', not a Vec2"));
    EC_CHECK_EQ_I(ec_push_int(S, 1), EC_OK);
    EC_CHECK_EQ_I(ec_call(S, m, "twice", 1), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "argument 1 of 'twice' must be 'Vec2', not an integer"));
    EC_CHECK_EQ_I(ec_get_top(S), 0);
done:
    ec_free(S);
}

/* Host structs allocated in an arena: natives read and write them through
 * pointers, and a stale pointer is refused like a NULL one. */
EC_TEST(host_struct_in_arena) {
    const char *src =
        "export void takes_arena(Arena *a) {}\n"
        "int main() {\n"
        "    Arena *a = arena_create(0);\n"
        "    Vec2 *v = new(a) Vec2{.x = 1, .y = 2};\n"
        "    vscale(v, 3);\n"
        "    print(\"%.1f %.1f %.1f\", v->x, v->y, vlen2(v));\n"
        "    arena_reset(a);\n"
        "    try { vscale(v, 1); } catch (error e) { print(\"%s %d\", e.message, e.code); }\n"
        "    arena_destroy(a);\n"
        "    return 0;\n"
        "}\n";
    Sink out;
    ec_State *S = new_state(&out, 0, EC_LIMIT_ERROR);
    ec_Module *m;
    int code = -1;
    if (!S) return;
    EC_CHECK_EQ_I(ec_register_type(S, &vec2_desc), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "void vscale(Vec2 *v, double k)", nat_vscale, NULL),
                  EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "double vlen2(const Vec2 *v)", nat_vlen2, NULL), EC_OK);
    /* Arena * does not cross the API. */
    EC_CHECK_EQ_I(ec_register_native(S, "void host_arena(Arena *a)", nat_vscale, NULL),
                  EC_ERR_ARG);
    m = load(t, S, "arena.ec", src);
    if (!m) goto done;
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 0);
    EC_CHECK_STR(out.buf, "3.0 6.0 45.0\nNULL Vec2 2\n");
    EC_CHECK(ec_find_function(S, m, "takes_arena") == NULL);
done:
    ec_free(S);
}

/* to_bytes produces the host's own C layout (on little-endian hosts), and
 * Bytes cross the API as their own type, never as text. */
typedef struct SavedRec {
    bool     on;
    int32_t  id;
    double   score;
    uint32_t ch;
    int32_t  kind;
    struct { uint8_t b; int16_t s; } in[2];
    float    f;
    int64_t  big;
} SavedRec;

static SavedRec g_saved;
static int   g_saved_n = -1;

static ec_Status nat_save_slot(ec_State *S, void *ud) {
    size_t n = 0;
    const void *p = ec_to_bytes(S, 1, &n);
    (void)ud;
    if (ec_type_of(S, 1) != EC_TYPE_BYTES) return ec_throw(S, 1, "not Bytes");
    if (n != sizeof g_saved) return ec_throw(S, 2, "%zu bytes", n);
    memcpy(&g_saved, p, sizeof g_saved);
    g_saved_n = (int)ec_to_int(S, 0);
    /* the same value is not a string */
    if (ec_to_string(S, 1, &n)[0] != '\0' || n != 0) return ec_throw(S, 3, "read as text");
    return EC_OK;
}

static ec_Status nat_load_slot(ec_State *S, void *ud) {
    SavedRec v = g_saved;
    (void)ud;
    v.id += 1;
    return ec_push_bytes(S, &v, sizeof v);
}

EC_TEST(host_bytes) {
    const char *src =
        "enum Kind { SMALL = 1, LARGE = 70000 };\n"
        "struct Inner { byte b; int16 s; };\n"
        "struct Rec { bool on; int id; double score; char c; Kind k; Inner in[2]; float f; long big; };\n"
        "export int roundtrip() {\n"
        "    Rec r = { .on = true, .id = 41, .score = 2.5, .c = 'x', .k = LARGE,\n"
        "              .in = { {1, -1}, {255, 300} }, .f = 0.5, .big = -7 };\n"
        "    save_slot(3, to_bytes(r));\n"
        "    Rec back;\n"
        "    if (!from_bytes(load_slot(), &back)) return -1;\n"
        "    return back.id + back.in[1].s;\n"
        "}\n"
        "export int count(Bytes b) { return b.len; }\n"
        "export Bytes echo(Bytes b) { return b; }\n";
    Sink out;
    ec_State *S = new_state(&out, 0, EC_LIMIT_ERROR);
    ec_Module *m;
    size_t n = 0;
    const unsigned char *p;
    if (!S) return;
    EC_CHECK_EQ_I(sizeof(SavedRec), 48);
    EC_CHECK_EQ_I(ec_register_native(S, "void save_slot(int n, Bytes data)", nat_save_slot, NULL),
                  EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "Bytes load_slot()", nat_load_slot, NULL), EC_OK);
    m = load(t, S, "bytes.ec", src);
    if (!m) goto done;
    EC_CHECK_EQ_I(ec_call(S, m, "roundtrip", 0), EC_OK);
    EC_CHECK_EQ_I(ec_to_int(S, -1), 42 + 300);
    ec_pop(S, 1);
    EC_CHECK_EQ_I(g_saved_n, 3);
    EC_CHECK(g_saved.on && g_saved.id == 41 && g_saved.score == 2.5 && g_saved.ch == 'x');
    EC_CHECK(g_saved.kind == 70000 && g_saved.in[0].b == 1 && g_saved.in[0].s == -1);
    EC_CHECK(g_saved.in[1].b == 255 && g_saved.in[1].s == 300);
    EC_CHECK(g_saved.f == 0.5f && g_saved.big == -7);

    /* Bytes from the host, with NUL and high bytes, and back */
    EC_CHECK_EQ_I(ec_push_bytes(S, "a\0\xff", 3), EC_OK);
    EC_CHECK_EQ_I(ec_type_of(S, -1), EC_TYPE_BYTES);
    EC_CHECK_EQ_I(ec_call(S, m, "echo", 1), EC_OK);
    p = (const unsigned char *)ec_to_bytes(S, -1, &n);
    EC_CHECK(n == 3 && p[0] == 'a' && p[1] == 0 && p[2] == 0xff);
    EC_CHECK_EQ_I(ec_call(S, m, "count", 1), EC_OK);
    EC_CHECK_EQ_I(ec_to_int(S, -1), 3);
    ec_pop(S, 1);
    EC_CHECK_EQ_I(ec_push_bytes(S, NULL, 0), EC_OK);
    EC_CHECK_EQ_I(ec_call(S, m, "count", 1), EC_OK);
    EC_CHECK_EQ_I(ec_to_int(S, -1), 0);
    ec_pop(S, 1);
    EC_CHECK_EQ_I(ec_push_bytes(S, NULL, 1), EC_ERR_ARG);
    /* a string is not Bytes, and an int reads as no bytes */
    EC_CHECK_EQ_I(ec_push_cstring(S, "abc"), EC_OK);
    EC_CHECK_EQ_I(ec_call(S, m, "count", 1), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "argument 1 of 'count' must be 'Bytes', not a string"));
    EC_CHECK_EQ_I(ec_push_int(S, 5), EC_OK);
    ec_to_bytes(S, -1, &n);
    EC_CHECK_EQ_I(n, 0);
    ec_pop(S, 1);
    EC_CHECK_EQ_I(ec_get_top(S), 0);
done:
    ec_free(S);
}

/* Every kind of member, with C padding between them. */
typedef struct Mixed {
    uint8_t  b;
    int32_t  i;
    double   d;
    bool     flag;
    int16_t  s;
    uint32_t ch;
    Vec2     pos;
    int8_t   small[3];
    uint64_t big;
    float    f;
} Mixed;

static ec_Status nat_bump(ec_State *S, void *ud) {
    Mixed x;
    (void)ud;
    if (ec_to_struct(S, 0, "Mixed", &x) != EC_OK) return ec_throw(S, 1, "bad");
    x.b++;
    x.i *= 2;
    x.d += 0.5;
    x.flag = !x.flag;
    x.s--;
    x.ch = 0x1F600; /* an emoji */
    x.pos.x += 1;
    x.small[2] = -7;
    x.big = UINT64_MAX;
    x.f = 0.25f;
    return ec_push_struct(S, "Mixed", &x);
}

EC_TEST(host_struct_layout) {
    static const ec_TypeDesc mixed = {
        EC_KIND_STRUCT, "Mixed",
        "byte b; int i; double d; bool flag; int16 s; char ch; Vec2 pos; int8 small[3];"
        " ulong big; float f;",
        sizeof(Mixed), NULL, NULL};
    const char *src = "int main() {\n"
                      "    Mixed m = {.b = 255, .i = 21, .d = 1.0, .flag = true, .s = -3,\n"
                      "               .ch = 'x', .pos = {.x = 1, .y = 2}, .small = {1, 2, 3}};\n"
                      "    Mixed r = bump(m);\n"
                      "    print(\"%d %d %.1f %s %d %c %.0f %.0f %d %d %d %d %.2f\", r.b, r.i, r.d,"
                      " r.flag, r.s, r.ch, r.pos.x, r.pos.y, r.small[0], r.small[1], r.small[2],"
                      " r.big, r.f);\n"
                      "    return sizeof(Mixed);\n"
                      "}\n";
    Sink out;
    ec_State *S = new_state(&out, 0, EC_LIMIT_ERROR);
    ec_Module *m;
    int code = 0;
    if (!S) return;
    EC_CHECK_EQ_I(ec_register_type(S, &vec2_desc), EC_OK);
    EC_CHECK_EQ_I(ec_register_type(S, &mixed), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "Mixed bump(Mixed m)", nat_bump, NULL), EC_OK);
    m = load(t, S, "mixed.ec", src);
    if (m) {
        EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
        /* byte 255 + 1 wraps in C */
        EC_CHECK_STR(out.buf,
                     "0 42 1.5 false -4 \xF0\x9F\x98\x80 2 2 1 2 -7 18446744073709551615 0.25\n");
        EC_CHECK_EQ_I(code, (int)sizeof(Mixed));
    }
    ec_free(S);
}

EC_TEST(host_struct_registration_errors) {
    ec_State *S = ec_new(NULL);
    ec_TypeDesc d;
    if (!S) return;
    d = vec2_desc;
    d.size = sizeof(Vec2) + 4;
    EC_CHECK_EQ_I(ec_register_type(S, &d), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "struct 'Vec2' has 8 bytes with these members, but the C struct has 12"));
    d = vec2_desc;
    d.fields = "string name;";
    EC_CHECK_EQ_I(ec_register_type(S, &d), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "its members must be numbers, bool, char, fixed-size arrays or host "
                         "structs, not 'string'"));
    d.fields = "float x; float x;";
    EC_CHECK_EQ_I(ec_register_type(S, &d), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "duplicate member 'x'"));
    d.fields = "float x; } int y; struct Z { int q;";
    EC_CHECK_EQ_I(ec_register_type(S, &d), EC_ERR_ARG);
    d.fields = NULL;
    EC_CHECK_EQ_I(ec_register_type(S, &d), EC_ERR_ARG);
    d = vec2_desc;
    d.name = "not a name";
    EC_CHECK_EQ_I(ec_register_type(S, &d), EC_ERR_ARG);
    d.name = "error";
    EC_CHECK_EQ_I(ec_register_type(S, &d), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "'error' is a built-in type and cannot be redefined"));
    d.kind = (ec_HostTypeKind)99;
    EC_CHECK_EQ_I(ec_register_type(S, &d), EC_ERR_ARG);
    /* after all those failures, the real one still works, once */
    EC_CHECK_EQ_I(ec_register_type(S, &vec2_desc), EC_OK);
    EC_CHECK_EQ_I(ec_register_type(S, &vec2_desc), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "'Vec2' is already declared by the host application"));
    ec_clear_diagnostics(S);
    {
        const char *src = "struct Vec2 { int a; };\nint main() { return 0; }\n";
        ec_Module *m = NULL;
        EC_CHECK_EQ_I(ec_load(S, "redef.ec", src, strlen(src), &m), EC_ERR_LOAD);
        EC_CHECK(has_diag(S, "'Vec2' is provided by the host application and cannot be "
                             "redefined"));
    }
    ec_free(S);
}

/* ---- handles and resources ---------------------------------------------------- */

typedef struct Robot {
    int x;
} Robot;

static ec_Status nat_get_robot(ec_State *S, void *ud) {
    return ec_push_handle(S, "Robot", ud);
}

static ec_Status nat_no_robot(ec_State *S, void *ud) {
    (void)ud;
    return ec_push_handle(S, "Robot", NULL);
}

static ec_Status nat_robot_move(ec_State *S, void *ud) {
    Robot *r = (Robot *)ec_to_handle(S, 0, "Robot");
    (void)ud;
    if (!r) return ec_throw(S, 1, "no robot");
    r->x += (int)ec_to_int(S, 1);
    return ec_push_int(S, r->x);
}

EC_TEST(host_handles) {
    static const ec_TypeDesc robot = {EC_KIND_HANDLE, "Robot", NULL, 0, NULL, NULL};
    const char *src = "Robot *saved;\n"
                      "export Robot *keep(Robot *r) { saved = r; return r; }\n"
                      "int main() {\n"
                      "    Robot *r = get_robot();\n"
                      "    print(\"%s %s\", r == get_robot(), no_robot() == NULL);\n"
                      "    robot_move(r, 5);\n"
                      "    try { robot_move(no_robot(), 1); } catch (error e) { print(\"%s\", e.message); }\n"
                      "    return robot_move(r, 2);\n"
                      "}\n";
    Sink out;
    ec_State *S = new_state(&out, 0, EC_LIMIT_ERROR);
    Robot bot = {10};
    ec_Module *m;
    int code = 0;
    if (!S) return;
    EC_CHECK_EQ_I(ec_register_type(S, &robot), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "Robot *get_robot()", nat_get_robot, &bot), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "Robot *no_robot()", nat_no_robot, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "int robot_move(Robot *r, int dx)", nat_robot_move, NULL),
                  EC_OK);
    m = load(t, S, "robot.ec", src);
    if (m) {
        EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
        EC_CHECK_EQ_I(code, 17);
        EC_CHECK_STR(out.buf, "true true\nno robot\n");
        /* handles cross ec_call */
        EC_CHECK_EQ_I(ec_push_handle(S, "Robot", &bot), EC_OK);
        EC_CHECK_EQ_I(ec_type_of(S, -1), EC_TYPE_HANDLE);
        EC_CHECK_EQ_I(ec_call(S, m, "keep", 1), EC_OK);
        EC_CHECK(ec_to_handle(S, -1, "Robot") == &bot);
        EC_CHECK(ec_to_handle(S, -1, NULL) == &bot);
        EC_CHECK(ec_to_handle(S, -1, "Vec2") == NULL);
        EC_CHECK(ec_close_handle(S, -1) == NULL); /* a plain handle is never closed */
        ec_pop(S, 1);
        EC_CHECK_EQ_I(ec_push_handle(S, "Nope", &bot), EC_ERR_ARG);
    }
    /* scripts only ever hold handles through pointers */
    {
        static const char *const bad[] = {
            "int main() { Robot r; return 0; }\n",
            "int main() { Robot *p = get_robot(); Robot r = *p; return 0; }\n",
            "int main() { Robot *p = new Robot; return 0; }\n",
            "int main() { return sizeof(Robot); }\n",
            "int main() { Robot *p = get_robot(); return p->x; }\n",
            ("typedef int (*MoveFn)(Robot *r, int dx);\n"
             "int main() { MoveFn f = robot_move; return 0; }\n"),
        };
        static const char *const msgs[] = {
            "'Robot' is a handle type of the host application; it can only be used through a "
            "pointer ('Robot *')",
            "cannot dereference a 'Robot *'",
            "'Robot' is a handle type of the host application",
            "'Robot' is a handle type of the host application",
            "has no",
            "'robot_move' is a native function of the host application and cannot be used as "
            "a function pointer",
        };
        size_t i;
        for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            ec_Module *bm = NULL;
            ec_clear_diagnostics(S);
            EC_CHECK_EQ_I(ec_load(S, "bad.ec", bad[i], strlen(bad[i]), &bm), EC_ERR_LOAD);
            if (!has_diag(S, msgs[i])) {
                ectest_fail(t, __FILE__, __LINE__, "case %u: no diagnostic '%s'", (unsigned)i,
                            msgs[i]);
                dump_diags(S);
            }
        }
    }
    ec_free(S);
}

typedef struct Files {
    int opened, closed, finalized;
    int next;
} Files;

static ec_Status nat_file_open(ec_State *S, void *ud) {
    Files *fs = (Files *)ud;
    size_t len;
    const char *name = ec_to_string(S, 0, &len);
    int *f;
    if (strcmp(name, "missing") == 0) return ec_push_handle(S, "File", NULL);
    f = (int *)malloc(sizeof *f);
    if (!f) return EC_ERR_MEMORY;
    *f = ++fs->next;
    fs->opened++;
    return ec_push_handle(S, "File", f);
}

static ec_Status nat_file_id(ec_State *S, void *ud) {
    int *f = (int *)ec_to_handle(S, 0, "File");
    (void)ud;
    if (!f) return ec_throw(S, 1, "NULL file");
    return ec_push_int(S, *f);
}

static ec_Status nat_file_close(ec_State *S, void *ud) {
    Files *fs = (Files *)ud;
    int *f = (int *)ec_close_handle(S, 0);
    if (!f) return ec_throw(S, 1, "NULL file");
    fs->closed++;
    free(f);
    return EC_OK;
}

static void file_finalize(void *ud, void *ptr) {
    Files *fs = (Files *)ud;
    fs->finalized++;
    free(ptr);
}

EC_TEST(host_resources) {
    const char *src = "int read_save() {\n"
                      "    File *file = file_open(\"save.dat\");\n"
                      "    if (file == NULL) { return -1; }\n"
                      "    defer file_close(file);\n"
                      "    return file_id(file);\n"
                      "}\n"
                      "void leak() { File *f = file_open(\"tmp\"); file_id(f); }\n"
                      "File *kept;\n"
                      "int main() {\n"
                      "    print(\"%d %s\", read_save(), file_open(\"missing\") == NULL);\n"
                      "    File *f = file_open(\"x\");\n"
                      "    file_close(f);\n"
                      "    try { file_id(f); } catch (error e) { print(\"%s\", e.message); }\n"
                      "    try { file_close(f); } catch (error e) { print(\"%s\", e.message); }\n"
                      "    for (int i = 0; i < 3; i++) leak();\n"
                      "    kept = file_open(\"kept\");\n"
                      "    return 0;\n"
                      "}\n";
    Files fs;
    ec_TypeDesc file = {EC_KIND_RESOURCE, "File", NULL, 0, file_finalize, NULL};
    Sink out;
    ec_State *S = new_state(&out, 0, EC_LIMIT_ERROR);
    ec_Module *m;
    int code = -1;
    if (!S) return;
    memset(&fs, 0, sizeof fs);
    file.ud = &fs;
    EC_CHECK_EQ_I(ec_register_type(S, &file), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "File *file_open(string name)", nat_file_open, &fs),
                  EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "int file_id(File *f)", nat_file_id, &fs), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "void file_close(File *f)", nat_file_close, &fs), EC_OK);
    m = load(t, S, "files.ec", src);
    if (m) {
        EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
        EC_CHECK_EQ_I(code, 0);
        EC_CHECK_STR(out.buf, "1 true\n"
                              "'File' was used after it was closed (argument 1 of 'file_id')\n"
                              "'File' was used after it was closed (argument 1 of 'file_close')\n");
        EC_CHECK_EQ_I(fs.opened, 6);
        EC_CHECK_EQ_I(fs.closed, 2);
        /* the three leaked files are finalized when collected */
        ec_collect_garbage(S);
        EC_CHECK_EQ_I(fs.finalized, 3);
    }
    ec_free(S); /* `kept` is still open: finalized now */
    EC_CHECK_EQ_I(fs.finalized, 4);
}

/* ---- host declarations ---------------------------------------------------------------- */

EC_TEST(host_declarations) {
    const char *src = "int main() {\n"
                      "    Mode m = HARD;\n"
                      "    Score s = MAX_SCORE;\n"
                      "    print(\"%s %d %s %d\", GREETING, s, m == HARD, NPLAYERS * 2);\n"
                      "    return 0;\n"
                      "}\n";
    Sink out;
    ec_State *S = new_state(&out, 0, EC_LIMIT_ERROR);
    ec_Module *m;
    if (!S) return;
    EC_CHECK_EQ_I(ec_declare(S, "const int NPLAYERS = 4;\n"
                                "enum Mode { EASY, HARD };\n"
                                "typedef long Score;\n"),
                  EC_OK);
    EC_CHECK_EQ_I(ec_declare(S, "const Score MAX_SCORE = 1000 * NPLAYERS;\n"
                                "const string GREETING = \"hi\";\n"),
                  EC_OK);
    m = load(t, S, "decl.ec", src);
    if (m) {
        EC_CHECK_EQ_I(ec_run_main(S, m, NULL), EC_OK);
        EC_CHECK_STR(out.buf, "hi 4000 true 8\n");
    }
    /* invalid declarations are rejected as a whole */
    EC_CHECK_EQ_I(ec_declare(S, "const int A = 1; int counter;"), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "'counter' must be a constant"));
    EC_CHECK_EQ_I(ec_declare(S, "int f() { return 1; }"), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "register native functions with ec_register_native"));
    EC_CHECK_EQ_I(ec_declare(S, "struct P { int x; };"), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "register host structs with ec_register_type"));
    EC_CHECK_EQ_I(ec_declare(S, "const int NPLAYERS = 5;"), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "'NPLAYERS' is already declared by the host application"));
    EC_CHECK_EQ_I(ec_declare(S, "const int B = ;"), EC_ERR_ARG);
    ec_clear_diagnostics(S);
    {
        /* `A` was not declared by the failed call */
        const char *use_a = "int main() { return A; }\n";
        const char *redef = "const int NPLAYERS = 2;\nint main() { return 0; }\n";
        ec_Module *bm = NULL;
        EC_CHECK_EQ_I(ec_load(S, "a.ec", use_a, strlen(use_a), &bm), EC_ERR_LOAD);
        EC_CHECK(has_diag(S, "undeclared identifier 'A'"));
        EC_CHECK_EQ_I(ec_load(S, "b.ec", redef, strlen(redef), &bm), EC_ERR_LOAD);
        EC_CHECK(has_diag(S, "'NPLAYERS' is provided by the host application"));
    }
    ec_free(S);
}

/* ---- callbacks and references ------------------------------------------------------------ */

static ec_Status nat_apply(ec_State *S, void *ud) {
    ec_Status st;
    (void)ud;
    if (ec_is_null(S, 0) && ec_to_int(S, 1) == 99) return ec_throw(S, 3, "no callback");
    /* apply(f, x): call f(x) and add one */
    if (ec_push_value(S, 1) != EC_OK) return EC_ERR_MEMORY;
    st = ec_call_value(S, 0, 1);
    if (st != EC_OK) return st;
    return ec_push_int(S, ec_to_int(S, -1) + 1);
}

static ec_Status nat_try_apply(ec_State *S, void *ud) {
    ec_Status st;
    (void)ud;
    /* like apply, but returns -1 if the callback fails */
    ec_push_value(S, 1);
    st = ec_call_value(S, 0, 1);
    if (st == EC_ERR_RUNTIME) {
        const ec_ErrorInfo *e = ec_last_error(S);
        return ec_push_int(S, e && e->code == 9 ? -1 : -2);
    }
    if (st != EC_OK) return st;
    return EC_OK; /* the callback's result is on top */
}

EC_TEST(host_callbacks) {
    const char *src = "typedef int (*IntFn)(int x);\n"
                      "int dbl(int x) { return x * 2; }\n"
                      "int fail(int x) { throw error{\"no \" + to_string(x), 9}; }\n"
                      "int nested(int x) { return apply(dbl, x) * 10; }\n"
                      "int main() {\n"
                      "    print(\"%d %d\", apply(dbl, 20), apply(nested, 1));\n"
                      "    try { apply(fail, 5); } catch (error e) {\n"
                      "        print(\"%s %d\", e.message, e.code);\n"
                      "        print(\"%s\", e.trace);\n"
                      "    }\n"
                      "    print(\"%d %d\", try_apply(fail, 1), try_apply(dbl, 4));\n"
                      "    IntFn none = NULL;\n"
                      "    try { apply(none, 1); } catch (error e) { print(\"%s\", e.message); }\n"
                      "    try { apply(none, 99); } catch (error e) { print(\"%s %d\", e.message, e.code); }\n"
                      "    return apply(fail, 7);\n"
                      "}\n";
    Sink out;
    ec_State *S = new_state(&out, 0, EC_LIMIT_ERROR);
    ec_Module *m;
    const ec_ErrorInfo *e;
    if (!S) return;
    EC_CHECK_EQ_I(ec_declare(S, "typedef int (*Callback)(int x);"), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "int apply(Callback f, int x)", nat_apply, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "int try_apply(Callback f, int x)", nat_try_apply, NULL),
                  EC_OK);
    ec_clear_diagnostics(S);
    m = load(t, S, "cb.ec", src);
    if (!m) goto done;
    EC_CHECK_EQ_I(ec_run_main(S, m, NULL), EC_ERR_RUNTIME);
    EC_CHECK(strstr(out.buf, "41 31\n"
                             "no 5 9\n"
                             "    at fail (cb.ec:3:") == out.buf);
    /* the trace runs through the native call into main */
    EC_CHECK(strstr(out.buf, "    at main (cb.ec:7:") != NULL);
    EC_CHECK(strstr(out.buf, "-1 8\n"
                             "native function 'apply' failed (EC_ERR_ARG)\n"
                             "no callback 3\n") != NULL);
    e = ec_last_error(S);
    EC_CHECK(e != NULL);
    if (e) {
        EC_CHECK_STR(e->message, "no 7");
        EC_CHECK_EQ_I(e->code, 9);
        EC_CHECK_STR(e->file, "cb.ec");
        EC_CHECK_EQ_U(e->line, 3);
    }
    EC_CHECK(has_diag(S, "ec_call_value: the function pointer is NULL"));
done:
    ec_free(S);
}

typedef struct Ticker {
    ec_Ref *cb;
    ec_Ref *label;
} Ticker;

static ec_Status nat_on_tick(ec_State *S, void *ud) {
    Ticker *tk = (Ticker *)ud;
    if (tk->cb) ec_ref_release(S, tk->cb);
    if (tk->label) ec_ref_release(S, tk->label);
    tk->cb = ec_ref_new(S, 0);
    tk->label = ec_ref_new(S, 1);
    return tk->cb && tk->label ? EC_OK : EC_ERR_MEMORY;
}

EC_TEST(host_refs) {
    const char *src = "int total;\n"
                      "void tick(int dt) { total += dt; print(\"tick %d -> %d\", dt, total); }\n"
                      "export int get_total() { return total; }\n"
                      "int main() {\n"
                      "    on_tick(tick, \"label\" + to_string(42));\n"
                      "    return 0;\n"
                      "}\n";
    Sink out;
    ec_State *S = new_state(&out, 0, EC_LIMIT_ERROR);
    Ticker tk = {NULL, NULL};
    ec_Module *m;
    int i;
    if (!S) return;
    EC_CHECK_EQ_I(ec_declare(S, "typedef void (*TickFn)(int dt);"), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "void on_tick(TickFn f, string label)", nat_on_tick, &tk),
                  EC_OK);
    m = load(t, S, "tick.ec", src);
    if (!m) goto done;
    EC_CHECK_EQ_I(ec_run_main(S, m, NULL), EC_OK);
    EC_CHECK(tk.cb != NULL && tk.label != NULL);
    if (!tk.cb || !tk.label) goto done;
    /* the references keep their values alive across collections */
    ec_collect_garbage(S);
    for (i = 1; i <= 3; i++) {
        EC_CHECK_EQ_I(ec_push_ref(S, tk.cb), EC_OK);
        EC_CHECK_EQ_I(ec_type_of(S, -1), EC_TYPE_FUNCTION);
        EC_CHECK_EQ_I(ec_push_int(S, i), EC_OK);
        EC_CHECK_EQ_I(ec_call_value(S, -2, 1), EC_OK);
        EC_CHECK_EQ_I(ec_get_top(S), 1); /* the function stays */
        ec_pop(S, 1);
        ec_collect_garbage(S);
    }
    EC_CHECK_EQ_I(ec_push_ref(S, tk.label), EC_OK);
    EC_CHECK_STR(ec_to_string(S, -1, NULL), "label42");
    ec_pop(S, 1);
    EC_CHECK_STR(out.buf, "tick 1 -> 1\ntick 2 -> 3\ntick 3 -> 6\n");
    /* a wrong argument type for the callback */
    EC_CHECK_EQ_I(ec_push_ref(S, tk.cb), EC_OK);
    EC_CHECK_EQ_I(ec_push_cstring(S, "x"), EC_OK);
    EC_CHECK_EQ_I(ec_call_value(S, -2, 1), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "argument 1 of 'tick' must be 'int', not a string"));
    EC_CHECK_EQ_I(ec_call_value(S, -1, 0), EC_ERR_ARG); /* not enough arguments */
    ec_pop(S, 1);
    EC_CHECK_EQ_I(ec_push_int(S, 1), EC_OK);
    EC_CHECK_EQ_I(ec_call_value(S, -1, 0), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "is not a function"));
    ec_pop(S, 1);
    EC_CHECK(ec_ref_new(S, 5) == NULL);
    ec_ref_release(S, tk.label); /* tk.cb is released by ec_free */
done:
    ec_free(S);
}

/* ---- function handles ------------------------------------------------------------------- */

EC_TEST(host_function_handles) {
    const char *src = "struct P { int x; };\n"
                      "int calls;\n"
                      "export int add(int a, byte b) { calls++; return a + b; }\n"
                      "export int count() { return calls; }\n"
                      "export void fail(int code) { throw error{\"failed\", code}; }\n"
                      "export int run(Callback f, int x) { return f == NULL ? -1 : f(x); }\n"
                      "int secret() { return 1; }\n"
                      "export int takes(P p) { return p.x; }\n";
    Sink out;
    ec_State *S = new_state(&out, 0, EC_LIMIT_ERROR);
    ec_Module *m;
    const ec_Function *add, *count, *fail, *run;
    const ec_ErrorInfo *e;
    int i;
    if (!S) return;
    EC_CHECK_EQ_I(ec_declare(S, "typedef int (*Callback)(int x);"), EC_OK);
    m = load(t, S, "fh.ec", src);
    if (!m) goto done;

    /* lookups that fail */
    EC_CHECK(ec_find_function(S, m, "missing") == NULL);
    EC_CHECK(has_diag(S, "module has no function named 'missing'"));
    EC_CHECK(ec_find_function(S, m, "secret") == NULL);
    EC_CHECK(has_diag(S, "function 'secret' is not exported"));
    EC_CHECK(ec_find_function(S, m, "takes") == NULL);
    EC_CHECK(has_diag(S, "function 'takes' cannot be called from C"));
    EC_CHECK(ec_find_function(S, m, "<top level>") == NULL);
    EC_CHECK(ec_find_function(S, m, NULL) == NULL);
    EC_CHECK(ec_find_function(NULL, m, "add") == NULL);
    EC_CHECK_EQ_I(ec_get_top(S), 0);

    add = ec_find_function(S, m, "add");
    count = ec_find_function(S, m, "count");
    fail = ec_find_function(S, m, "fail");
    run = ec_find_function(S, m, "run");
    EC_CHECK(add && count && fail && run);
    if (!add || !count || !fail || !run) goto done;
    EC_CHECK(ec_find_function(S, m, "add") == add); /* the same handle again */

    /* a handle obtained once and used in later calls, across collections */
    for (i = 0; i < 3; i++) {
        EC_CHECK_EQ_I(ec_push_int(S, 40), EC_OK);
        EC_CHECK_EQ_I(ec_push_int(S, i), EC_OK);
        EC_CHECK_EQ_I(ec_call_function(S, add, 2), EC_OK);
        EC_CHECK_EQ_I(ec_get_top(S), 1);
        EC_CHECK_EQ_I((int)ec_to_int(S, -1), 40 + i);
        ec_pop(S, 1);
        ec_collect_garbage(S);
    }
    /* handles and ec_call reach the same function */
    EC_CHECK_EQ_I(ec_call(S, m, "count", 0), EC_OK);
    EC_CHECK_EQ_I((int)ec_to_int(S, -1), 3);
    EC_CHECK_EQ_I(ec_call_function(S, count, 0), EC_OK);
    EC_CHECK_EQ_I((int)ec_to_int(S, -1), 3);
    ec_pop(S, 2);

    /* wrong arguments: popped, with the same diagnostics as ec_call */
    EC_CHECK_EQ_I(ec_push_cstring(S, "x"), EC_OK);
    EC_CHECK_EQ_I(ec_push_int(S, 1), EC_OK);
    EC_CHECK_EQ_I(ec_call_function(S, add, 2), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "argument 1 of 'add' must be 'int', not a string"));
    EC_CHECK_EQ_I(ec_push_int(S, 1), EC_OK);
    EC_CHECK_EQ_I(ec_push_int(S, 256), EC_OK);
    EC_CHECK_EQ_I(ec_call_function(S, add, 2), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "argument 2 of 'add' is 256, which does not fit in 'byte'"));
    EC_CHECK_EQ_I(ec_push_int(S, 1), EC_OK);
    EC_CHECK_EQ_I(ec_call_function(S, add, 1), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "'add' expects 2 arguments but 1 was given"));
    EC_CHECK_EQ_I(ec_get_top(S), 0);
    EC_CHECK_EQ_I(ec_call_function(S, add, 2), EC_ERR_ARG); /* not enough on the stack */
    EC_CHECK(has_diag(S, "ec_call_function: 2 arguments requested but the stack holds 0"));
    EC_CHECK_EQ_I(ec_push_int(S, 1), EC_OK);
    EC_CHECK_EQ_I(ec_call_function(S, NULL, 1), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "ec_call_function: the function is NULL"));
    EC_CHECK_EQ_I(ec_get_top(S), 0);
    EC_CHECK_EQ_I(ec_call_function(NULL, add, 0), EC_ERR_ARG);
    EC_CHECK_EQ_I(ec_call_function(S, add, -1), EC_ERR_ARG);

    /* an uncaught error through a handle */
    EC_CHECK_EQ_I(ec_push_int(S, 12), EC_OK);
    EC_CHECK_EQ_I(ec_call_function(S, fail, 1), EC_ERR_RUNTIME);
    EC_CHECK_EQ_I(ec_get_top(S), 0);
    e = ec_last_error(S);
    EC_CHECK(e != NULL);
    if (e) {
        EC_CHECK_STR(e->message, "failed");
        EC_CHECK_EQ_I(e->code, 12);
        EC_CHECK_STR(e->file, "fh.ec");
    }

    /* pushed as function pointers: ec_to_function gives back the handle,
     * and scripts can call them */
    EC_CHECK_EQ_I(ec_push_function(S, add), EC_OK);
    EC_CHECK_EQ_I(ec_type_of(S, -1), EC_TYPE_FUNCTION);
    EC_CHECK(!ec_is_null(S, -1));
    EC_CHECK(ec_to_function(S, -1) == add);
    EC_CHECK_EQ_I(ec_push_int(S, 1), EC_OK);
    EC_CHECK_EQ_I(ec_push_int(S, 2), EC_OK);
    EC_CHECK_EQ_I(ec_call_value(S, -3, 2), EC_OK);
    EC_CHECK_EQ_I((int)ec_to_int(S, -1), 3);
    ec_pop(S, 2);
    EC_CHECK_EQ_I(ec_push_function(S, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_type_of(S, -1), EC_TYPE_FUNCTION);
    EC_CHECK(ec_is_null(S, -1));
    EC_CHECK(ec_to_function(S, -1) == NULL);
    EC_CHECK_EQ_I(ec_push_int(S, 5), EC_OK);
    EC_CHECK_EQ_I(ec_call_function(S, run, 2), EC_OK); /* run(NULL, 5) */
    EC_CHECK_EQ_I((int)ec_to_int(S, -1), -1);
    ec_pop(S, 1);
    EC_CHECK_EQ_I(ec_push_function(S, add), EC_OK); /* int add(int, byte) is not a Callback */
    EC_CHECK_EQ_I(ec_push_int(S, 5), EC_OK);
    EC_CHECK_EQ_I(ec_call_function(S, run, 2), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "argument 1 of 'run' must be 'function pointer', not a function of another type"));
    EC_CHECK_EQ_I(ec_push_int(S, 7), EC_OK);
    EC_CHECK(ec_to_function(S, -1) == NULL); /* not a function */
    EC_CHECK(ec_to_function(S, 5) == NULL);  /* no value there */
    EC_CHECK(ec_to_function(NULL, -1) == NULL);
    ec_pop(S, 1);
    EC_CHECK_EQ_I(ec_get_top(S), 0);
    EC_CHECK_EQ_I(ec_push_function(NULL, add), EC_ERR_ARG);
done:
    ec_free(S);
}

typedef struct Saved {
    const ec_Function *cb;
} Saved;

/* keep(f): remember a callback as a handle, with no reference */
static ec_Status nat_keep(ec_State *S, void *ud) {
    ((Saved *)ud)->cb = ec_to_function(S, 0);
    return EC_OK;
}

/* call_kept(x): call the kept callback from inside a native */
static ec_Status nat_call_kept(ec_State *S, void *ud) {
    ec_Status st;
    if (ec_push_value(S, 0) != EC_OK) return EC_ERR_MEMORY;
    st = ec_call_function(S, ((Saved *)ud)->cb, 1);
    if (st != EC_OK) return st;
    return ec_push_int(S, ec_to_int(S, -1) * 100);
}

static int table_read(void *ud, const char *path, char **data, size_t *len) {
    const char *const *f;
    for (f = (const char *const *)ud; f[0]; f += 2) {
        if (strcmp(f[0], path) == 0) {
            *len = strlen(f[1]);
            *data = (char *)malloc(*len + 1);
            if (!*data) return -1;
            memcpy(*data, f[1], *len + 1);
            return 0;
        }
    }
    return -1;
}

static void table_free(void *ud, char *data, size_t len) {
    (void)ud;
    (void)len;
    free(data);
}

/* Callbacks kept as handles, including functions of an imported module. */
EC_TEST(host_function_handle_callbacks) {
    static const char *const files[] = {
        "main.ec", "import \"lib\";\n"
                   "int local(int x) { return x + 1; }\n"
                   "export void use_lib() { keep(triple); }\n"
                   "export void use_local() { keep(local); }\n"
                   "export int nested(int x) { return call_kept(x); }\n",
        "lib.ec", "int scale = 3;\n"
                  "export int triple(int x) { return x * scale; }\n",
        NULL, NULL};
    Saved saved = {NULL};
    ec_Config cfg;
    ec_State *S;
    ec_Module *m = NULL;
    const ec_Function *triple, *local, *nested;
    ec_config_init(&cfg);
    cfg.read_file = table_read;
    cfg.free_file = table_free;
    cfg.file_ud = (void *)files;
    S = ec_new(&cfg);
    if (!S) return;
    EC_CHECK_EQ_I(ec_declare(S, "typedef int (*Callback)(int x);"), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "void keep(Callback f)", nat_keep, &saved), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "int call_kept(int x)", nat_call_kept, &saved), EC_OK);
    EC_CHECK_EQ_I(ec_load_file(S, "main.ec", &m), EC_OK);
    if (!m) {
        dump_diags(S);
        goto done;
    }
    nested = ec_find_function(S, m, "nested");
    EC_CHECK(nested != NULL);
    EC_CHECK(ec_find_function(S, m, "triple") == NULL); /* imported, not m's own */

    /* a callback from the imported module */
    EC_CHECK_EQ_I(ec_call(S, m, "use_lib", 0), EC_OK);
    triple = saved.cb;
    EC_CHECK(triple != NULL);
    if (!triple || !nested) goto done;
    ec_collect_garbage(S); /* no reference is needed to keep it */
    EC_CHECK_EQ_I(ec_push_int(S, 5), EC_OK);
    EC_CHECK_EQ_I(ec_call_function(S, triple, 1), EC_OK);
    EC_CHECK_EQ_I((int)ec_to_int(S, -1), 15); /* lib's globals were initialized */
    ec_pop(S, 1);
    /* through a native called by the script */
    EC_CHECK_EQ_I(ec_push_int(S, 2), EC_OK);
    EC_CHECK_EQ_I(ec_call_function(S, nested, 1), EC_OK);
    EC_CHECK_EQ_I((int)ec_to_int(S, -1), 600);
    ec_pop(S, 1);

    /* a function that is not exported can still be a callback */
    EC_CHECK_EQ_I(ec_call(S, m, "use_local", 0), EC_OK);
    local = saved.cb;
    EC_CHECK(local != NULL && local != triple);
    if (!local) goto done;
    EC_CHECK_EQ_I(ec_push_int(S, 9), EC_OK);
    EC_CHECK_EQ_I(ec_call_function(S, local, 1), EC_OK);
    EC_CHECK_EQ_I((int)ec_to_int(S, -1), 10);
    ec_pop(S, 1);
    /* the earlier handle is still valid after later loads */
    EC_CHECK_EQ_I(ec_load(S, "other.ec", "export int one() { return 1; }\n", 31, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_push_int(S, 1), EC_OK);
    EC_CHECK_EQ_I(ec_call_function(S, triple, 1), EC_OK);
    EC_CHECK_EQ_I((int)ec_to_int(S, -1), 3);
    ec_pop(S, 1);
done:
    ec_free(S);
}

/* A call through a handle can yield and be resumed, like ec_call. */
EC_TEST(host_function_handle_yield) {
    const char *src = "export long count(int n) {\n"
                      "    long s = 0;\n"
                      "    for (int i = 0; i < n; i++) s += i;\n"
                      "    return s;\n"
                      "}\n";
    Sink out;
    ec_State *S = new_state(&out, 50, EC_LIMIT_YIELD);
    ec_Module *m;
    const ec_Function *count;
    ec_Status st;
    int yields = 0;
    if (!S) return;
    m = load(t, S, "yh.ec", src);
    if (!m) goto done;
    count = ec_find_function(S, m, "count");
    EC_CHECK(count != NULL);
    if (!count) goto done;
    EC_CHECK_EQ_I(ec_push_int(S, 500), EC_OK);
    st = ec_call_function(S, count, 1);
    while (st == EC_YIELD) {
        yields++;
        EC_CHECK_EQ_I(ec_push_int(S, 1), EC_OK);
        EC_CHECK_EQ_I(ec_call_function(S, count, 1), EC_ERR_ARG); /* busy */
        EC_CHECK_EQ_I(ec_get_top(S), 0);
        st = ec_resume(S);
    }
    EC_CHECK_EQ_I(st, EC_OK);
    EC_CHECK(yields >= 5);
    EC_CHECK_EQ_I(ec_to_int(S, -1), 124750);
    ec_pop(S, 1);
    EC_CHECK(has_diag(S, "ec_call_function: a run is suspended"));
done:
    ec_free(S);
}

/* ---- yield and resume ------------------------------------------------------------------- */

EC_TEST(host_yield_resume) {
    const char *src = "int g = setup();\n"
                      "int setup() { int s = 0; for (int i = 0; i < 100; i++) s += i; return s; }\n"
                      "export long count(int n) {\n"
                      "    long s = 0;\n"
                      "    for (int i = 0; i < n; i++) s += i;\n"
                      "    return s;\n"
                      "}\n"
                      "int main() {\n"
                      "    print(\"%d %d\", g, count(1000));\n"
                      "    return 7;\n"
                      "}\n";
    Sink out;
    ec_State *S = new_state(&out, 50, EC_LIMIT_YIELD);
    ec_Module *m;
    ec_Status st;
    int code = 0, yields = 0;
    if (!S) return;
    m = load(t, S, "y.ec", src);
    if (!m) goto done;
    /* ec_call: initializers run first, and both can yield */
    EC_CHECK_EQ_I(ec_push_int(S, 500), EC_OK);
    st = ec_call(S, m, "count", 1);
    while (st == EC_YIELD) {
        yields++;
        EC_CHECK_EQ_I(ec_push_int(S, 1), EC_OK);
        EC_CHECK_EQ_I(ec_call(S, m, "count", 1), EC_ERR_ARG); /* busy */
        EC_CHECK_EQ_I(ec_get_top(S), 0);
        ec_collect_garbage(S);
        st = ec_resume(S);
    }
    EC_CHECK_EQ_I(st, EC_OK);
    EC_CHECK(yields > 10);
    EC_CHECK_EQ_I(ec_to_int(S, -1), 124750);
    ec_pop(S, 1);
    EC_CHECK(has_diag(S, "a run is suspended"));
    EC_CHECK_EQ_I(ec_resume(S), EC_ERR_ARG); /* nothing to resume */

    /* main stores its exit code when it finishes */
    yields = 0;
    st = ec_run_main(S, m, &code);
    while (st == EC_YIELD) {
        yields++;
        st = ec_resume(S);
    }
    EC_CHECK_EQ_I(st, EC_OK);
    EC_CHECK_EQ_I(code, 7);
    EC_CHECK(yields > 10);
    EC_CHECK_STR(out.buf, "4950 499500\n");

    /* a suspended run can be dropped */
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_YIELD);
    ec_cancel(S);
    EC_CHECK_EQ_I(ec_resume(S), EC_ERR_ARG);
    EC_CHECK_EQ_I(ec_push_int(S, 3), EC_OK);
    st = ec_call(S, m, "count", 1);
    EC_CHECK_EQ_I(st, EC_OK);
    EC_CHECK_EQ_I(ec_to_int(S, -1), 3);
done:
    ec_free(S);
}

static ec_Status nat_run_cb(ec_State *S, void *ud) {
    (void)ud;
    return ec_call_value(S, 0, 0);
}

static ec_Status nat_swallow_cb(ec_State *S, void *ud) {
    ec_Status st = ec_call_value(S, 0, 0);
    (void)ud;
    return ec_push_bool(S, st == EC_OK);
}

/* A script called from a native cannot yield, and the budget is shared. */
EC_TEST(host_limits_in_callbacks) {
    const char *src = "void spin() { for (;;) {} }\n"
                      "void quick() {}\n"
                      "export bool swallow_spin() { bool ok = swallow(spin); quick(); return ok; }\n"
                      "int main() { run(spin); return 0; }\n";
    Sink out;
    ec_State *S = new_state(&out, 1000, EC_LIMIT_YIELD);
    ec_Module *m;
    const ec_ErrorInfo *e;
    if (!S) return;
    EC_CHECK_EQ_I(ec_declare(S, "typedef void (*Fn)();"), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "void run(Fn f)", nat_run_cb, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "bool swallow(Fn f)", nat_swallow_cb, NULL), EC_OK);
    m = load(t, S, "lim.ec", src);
    if (!m) goto done;
    EC_CHECK_EQ_I(ec_run_main(S, m, NULL), EC_ERR_LIMIT);
    e = ec_last_error(S);
    EC_CHECK(e != NULL && e->status == EC_ERR_LIMIT);
    if (e)
        EC_CHECK_STR(e->message, "instruction limit exceeded (a script called from a native "
                                 "function cannot yield)");
    /* swallowing the failure does not reset the budget: the caller (a
     * top-level run, which can yield) suspends at its next call */
    EC_CHECK_EQ_I(ec_call(S, m, "swallow_spin", 0), EC_YIELD);
    EC_CHECK_EQ_I(ec_get_top(S), 0);
    EC_CHECK_EQ_I(ec_resume(S), EC_OK);
    EC_CHECK_EQ_I(ec_get_top(S), 1);
    EC_CHECK_EQ_I(ec_type_of(S, -1), EC_TYPE_BOOL);
    EC_CHECK_EQ_I(ec_to_bool(S, -1), 0);
done:
    ec_free(S);
}

/* An initializer's error is not caught by the called function's catch. */
EC_TEST(host_init_error_not_caught) {
    const char *src = "int boom() { throw error{\"init failed\", 1}; }\n"
                      "int g = boom();\n"
                      "export int f() { try { return 1; } catch (error e) { return 2; } }\n";
    Sink out;
    ec_State *S = new_state(&out, 0, EC_LIMIT_ERROR);
    ec_Module *m;
    const ec_ErrorInfo *e;
    if (!S) return;
    m = load(t, S, "init.ec", src);
    if (!m) goto done;
    EC_CHECK_EQ_I(ec_call(S, m, "f", 0), EC_ERR_RUNTIME);
    e = ec_last_error(S);
    EC_CHECK(e != NULL);
    if (e) {
        EC_CHECK_STR(e->message, "init failed");
        EC_CHECK(strstr(e->trace, "at <top level>") != NULL);
        EC_CHECK(strstr(e->trace, "at f ") == NULL);
    }
    EC_CHECK_EQ_I(ec_get_top(S), 0);
done:
    ec_free(S);
}

/* ---- custom allocators ------------------------------------------------------------------ */

typedef struct Counter {
    size_t live, allocs, frees;
} Counter;

static void *counting_alloc(void *ud, void *p, size_t old_size, size_t new_size) {
    Counter *c = (Counter *)ud;
    void *q;
    if (new_size == 0) {
        if (p) c->frees++;
        free(p);
        c->live -= old_size;
        return NULL;
    }
    q = realloc(p, new_size);
    if (q) {
        c->live = c->live - old_size + new_size;
        if (!p) c->allocs++;
    }
    return q;
}

EC_TEST(host_custom_allocator) {
    const char *src = "int main() {\n"
                      "    Robot *r = get_robot();\n"
                      "    string s = \"\";\n"
                      "    for (int i = 0; i < 100; i++) s = s + to_string(robot_move(r, 1));\n"
                      "    return s.len;\n"
                      "}\n";
    static const ec_TypeDesc robot = {EC_KIND_HANDLE, "Robot", NULL, 0, NULL, NULL};
    Counter c = {0, 0, 0};
    ec_Config cfg;
    ec_State *S;
    ec_Module *m;
    ec_Ref *ref;
    Robot bot = {0};
    int code = 0;
    ec_config_init(&cfg);
    cfg.alloc = counting_alloc;
    cfg.alloc_ud = &c;
    S = ec_new(&cfg);
    if (!S) return;
    EC_CHECK(c.live > 0);
    EC_CHECK_EQ_U(ec_memory_used(S), c.live);
    EC_CHECK_EQ_I(ec_register_type(S, &robot), EC_OK);
    EC_CHECK_EQ_I(ec_register_type(S, &vec2_desc), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "Robot *get_robot()", nat_get_robot, &bot), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "int robot_move(Robot *r, int dx)", nat_robot_move, NULL),
                  EC_OK);
    m = load(t, S, "alloc.ec", src);
    if (m) {
        EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
        EC_CHECK_EQ_I(code, 9 * 1 + 90 * 2 + 3);
        EC_CHECK_EQ_U(ec_memory_used(S), c.live);
    }
    {
        Vec2 v = {1, 2};
        EC_CHECK_EQ_I(ec_push_struct(S, "Vec2", &v), EC_OK);
        ref = ec_ref_new(S, -1); /* left for ec_free to release */
        EC_CHECK(ref != NULL);
        ec_pop(S, 1);
    }
    ec_free(S);
    EC_CHECK_EQ_U(c.live, 0);
    EC_CHECK_EQ_U(c.allocs, c.frees);
}

/* The memory limit applies to host data too, and failures leave the state usable. */
EC_TEST(host_memory_limit) {
    ec_Config cfg;
    ec_State *S;
    int i, failed = 0;
    ec_config_init(&cfg);
    cfg.memory_limit = 256u << 10;
    S = ec_new(&cfg);
    if (!S) return;
    EC_CHECK_EQ_I(ec_register_type(S, &vec2_desc), EC_OK);
    for (i = 0; i < 100000 && !failed; i++) {
        Vec2 v = {(float)i, 0};
        if (ec_push_struct(S, "Vec2", &v) != EC_OK) failed = 1;
    }
    EC_CHECK(failed);
    ec_pop(S, ec_get_top(S));
    ec_collect_garbage(S);
    {
        Vec2 v = {1, 2}, r;
        EC_CHECK_EQ_I(ec_push_struct(S, "Vec2", &v), EC_OK);
        EC_CHECK_EQ_I(ec_to_struct(S, -1, "Vec2", &r), EC_OK);
        EC_CHECK(r.y == 2);
    }
    ec_free(S);
}

static const ectest_case cases[] = {
    {"host_struct_values_and_pointers", host_struct_values_and_pointers},
    {"host_struct_in_arena", host_struct_in_arena},
    {"host_bytes", host_bytes},
    {"host_struct_layout", host_struct_layout},
    {"host_struct_registration_errors", host_struct_registration_errors},
    {"host_handles", host_handles},
    {"host_resources", host_resources},
    {"host_declarations", host_declarations},
    {"host_callbacks", host_callbacks},
    {"host_refs", host_refs},
    {"host_function_handles", host_function_handles},
    {"host_function_handle_callbacks", host_function_handle_callbacks},
    {"host_function_handle_yield", host_function_handle_yield},
    {"host_yield_resume", host_yield_resume},
    {"host_limits_in_callbacks", host_limits_in_callbacks},
    {"host_init_error_not_caught", host_init_error_not_caught},
    {"host_custom_allocator", host_custom_allocator},
    {"host_memory_limit", host_memory_limit},
};

int main(int argc, char **argv) {
    return ectest_run(cases, sizeof cases / sizeof cases[0], argc, argv);
}
