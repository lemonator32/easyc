/*
 * janet_host.c - the embedding comparison task, with Janet.
 *
 * Register two native functions, load a script, call a script function
 * (once successfully, once so that it raises an error), then time a million
 * calls from C into the script and a million from the script into C.
 */
#include "common.h"

#include <janet.h>

static Janet log_line(int32_t argc, Janet *argv) {
    janet_fixarity(argc, 1);
    printf("[script] %s\n", janet_getcstring(argv, 0));
    return janet_wrap_nil();
}

static Janet host_add(int32_t argc, Janet *argv) {
    janet_fixarity(argc, 2);
    return janet_wrap_number(janet_getnumber(argv, 0) + janet_getnumber(argv, 1));
}

static const JanetReg natives[] = {
    {"log-line", log_line, NULL},
    {"host-add", host_add, NULL},
    {NULL, NULL, NULL},
};

/* The script function `name`, kept alive by the (rooted) environment. */
static JanetFunction *script_fn(JanetTable *env, const char *name) {
    Janet f;
    if (janet_resolve(env, janet_csymbol(name), &f) == JANET_BINDING_NONE ||
        !janet_checktype(f, JANET_FUNCTION))
        return NULL;
    return janet_unwrap_function(f);
}

static int fail(Janet err) {
    fprintf(stderr, "error: %s\n", (const char *)janet_to_string(err));
    janet_deinit();
    return 1;
}

int main(int argc, char **argv) {
    JanetTable *env;
    JanetFunction *score, *inc, *sum_native;
    JanetFiber *fiber = NULL;
    Janet args[2], out;
    size_t len;
    char *src;
    double x = 0, total;
    uint64_t t0, setup, to_script, to_c;
    int i;

    if (argc != 2 || !(src = read_file(argv[1], &len))) return 2;

    t0 = now_ns();
    janet_init();
    env = janet_core_env(NULL);
    janet_gcroot(janet_wrap_table(env)); /* keeps the script's functions alive */
    janet_cfuns(env, NULL, natives);
    if (janet_dobytes(env, (const uint8_t *)src, (int32_t)len, argv[1], &out) != 0) {
        janet_deinit();
        return 1;
    }
    score = script_fn(env, "score");
    inc = script_fn(env, "inc");
    sum_native = script_fn(env, "sum-native");
    if (!score || !inc || !sum_native) return fail(janet_cstringv("missing function"));
    setup = now_ns() - t0;
    free(src);

    /* (score "Ada" 30) succeeds; (score "Bob" 0) raises an error. */
    args[0] = janet_cstringv("Ada");
    args[1] = janet_wrap_number(30);
    if (janet_pcall(score, 2, args, &out, &fiber) != JANET_SIGNAL_OK) return fail(out);
    janet_gcroot(janet_wrap_fiber(fiber)); /* reused between calls */
    printf("score: %.0f\n", janet_unwrap_number(out));
    args[0] = janet_cstringv("Bob");
    args[1] = janet_wrap_number(0);
    if (janet_pcall(score, 2, args, &out, &fiber) != JANET_SIGNAL_ERROR) return fail(out);
    printf("error: %s\n", (const char *)janet_to_string(out));

    /* Reusing one fiber for every call avoids creating a fiber per call. */
    t0 = now_ns();
    for (i = 0; i < CALLS; i++) {
        args[0] = janet_wrap_number(x);
        if (janet_pcall(inc, 1, args, &out, &fiber) != JANET_SIGNAL_OK) return fail(out);
        x = janet_unwrap_number(out);
    }
    to_script = now_ns() - t0;

    t0 = now_ns();
    args[0] = janet_wrap_number(CALLS);
    if (janet_pcall(sum_native, 1, args, &out, &fiber) != JANET_SIGNAL_OK) return fail(out);
    total = janet_unwrap_number(out);
    to_c = now_ns() - t0;

    printf("calls: %.0f %.0f\n", x, total);
    report_times(setup, to_script, to_c);
    janet_deinit();
    return 0;
}
