/*
 * easyc_host.c - the embedding comparison task, with EasyC.
 *
 * Register two native functions, load a script, call a script function
 * (once successfully, once so that it throws), then time a million calls
 * from C into the script and a million from the script into C.
 */
#include "common.h"

#include <easyc.h>

static ec_Status log_line(ec_State *S, void *ud) {
    (void)ud;
    printf("[script] %s\n", ec_to_string(S, 0, NULL));
    return EC_OK;
}

static ec_Status host_add(ec_State *S, void *ud) {
    (void)ud;
    return ec_push_int(S, ec_to_int(S, 0) + ec_to_int(S, 1));
}

static int fail(ec_State *S) {
    size_t n, i;
    const ec_Diagnostic *d = ec_diagnostics(S, &n);
    for (i = 0; i < n; i++) fprintf(stderr, "%s:%u: %s\n", d[i].file, d[i].line, d[i].message);
    if (ec_last_error(S)) fprintf(stderr, "error: %s\n", ec_last_error(S)->message);
    ec_free(S);
    return 1;
}

int main(int argc, char **argv) {
    ec_Config cfg;
    ec_State *S;
    ec_Module *m;
    const ec_Function *score, *inc, *sum_native;
    size_t len;
    char *src;
    int64_t x = 0, total;
    uint64_t t0, setup, to_script, to_c;
    int i;

    if (argc != 2 || !(src = read_file(argv[1], &len))) return 2;

    t0 = now_ns();
    ec_config_init(&cfg);
    S = ec_new(&cfg);
    if (!S) return 1;
    if (ec_register_native(S, "void log_line(string msg)", log_line, NULL) != EC_OK ||
        ec_register_native(S, "int host_add(int a, int b)", host_add, NULL) != EC_OK ||
        ec_load(S, argv[1], src, len, &m) != EC_OK)
        return fail(S);
    score = ec_find_function(S, m, "score");
    inc = ec_find_function(S, m, "inc");
    sum_native = ec_find_function(S, m, "sum_native");
    if (!score || !inc || !sum_native) return fail(S);
    setup = now_ns() - t0;
    free(src);

    /* score("Ada", 30) succeeds; score("Bob", 0) throws. */
    ec_push_cstring(S, "Ada");
    ec_push_int(S, 30);
    if (ec_call_function(S, score, 2) != EC_OK) return fail(S);
    printf("score: %lld\n", (long long)ec_to_int(S, -1));
    ec_pop(S, 1);
    ec_push_cstring(S, "Bob");
    ec_push_int(S, 0);
    if (ec_call_function(S, score, 2) != EC_ERR_RUNTIME) return fail(S);
    printf("error: %s\n", ec_last_error(S)->message);

    t0 = now_ns();
    for (i = 0; i < CALLS; i++) {
        ec_push_int(S, x);
        if (ec_call_function(S, inc, 1) != EC_OK) return fail(S);
        x = ec_to_int(S, -1);
        ec_pop(S, 1);
    }
    to_script = now_ns() - t0;

    t0 = now_ns();
    ec_push_int(S, CALLS);
    if (ec_call_function(S, sum_native, 1) != EC_OK) return fail(S);
    total = ec_to_int(S, -1);
    ec_pop(S, 1);
    to_c = now_ns() - t0;

    printf("calls: %lld %lld\n", (long long)x, (long long)total);
    report_times(setup, to_script, to_c);
    ec_free(S);
    return 0;
}
