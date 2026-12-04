/*
 * wren_host.c - the embedding comparison task, with Wren.
 *
 * Register two native functions, load a script, call a script function
 * (once successfully, once so that it aborts), then time a million calls
 * from C into the script and a million from the script into C.
 */
#include "common.h"

#include <string.h>
#include <wren.h>

/* Wren reports errors only through the error callback: keep the last one. */
static char last_error[256];

static void log_line(WrenVM *vm) {
    printf("[script] %s\n", wrenGetSlotString(vm, 1));
}

static void host_add(WrenVM *vm) {
    wrenSetSlotDouble(vm, 0, wrenGetSlotDouble(vm, 1) + wrenGetSlotDouble(vm, 2));
}

static WrenForeignMethodFn bind_method(WrenVM *vm, const char *module, const char *cls,
                                       bool is_static, const char *signature) {
    (void)vm;
    if (strcmp(module, "main") != 0 || strcmp(cls, "Game") != 0 || !is_static) return NULL;
    if (strcmp(signature, "logLine(_)") == 0) return log_line;
    if (strcmp(signature, "hostAdd(_,_)") == 0) return host_add;
    return NULL;
}

static void on_error(WrenVM *vm, WrenErrorType type, const char *module, int line,
                     const char *msg) {
    (void)vm;
    if (type == WREN_ERROR_COMPILE) fprintf(stderr, "%s:%d: %s\n", module, line, msg);
    if (type == WREN_ERROR_RUNTIME) snprintf(last_error, sizeof last_error, "%s", msg);
}

static int fail(WrenVM *vm) {
    fprintf(stderr, "error: %s\n", last_error);
    wrenFreeVM(vm);
    return 1;
}

int main(int argc, char **argv) {
    WrenConfiguration cfg;
    WrenVM *vm;
    WrenHandle *game, *score, *inc, *sum_native;
    size_t len;
    char *src;
    double x = 0, total;
    uint64_t t0, setup, to_script, to_c;
    int i;

    if (argc != 2 || !(src = read_file(argv[1], &len))) return 2;

    t0 = now_ns();
    wrenInitConfiguration(&cfg);
    cfg.bindForeignMethodFn = bind_method;
    cfg.errorFn = on_error;
    vm = wrenNewVM(&cfg);
    if (wrenInterpret(vm, "main", src) != WREN_RESULT_SUCCESS) return fail(vm);
    wrenEnsureSlots(vm, 3);
    wrenGetVariable(vm, "main", "Game", 0);
    game = wrenGetSlotHandle(vm, 0);
    score = wrenMakeCallHandle(vm, "score(_,_)");
    inc = wrenMakeCallHandle(vm, "inc(_)");
    sum_native = wrenMakeCallHandle(vm, "sumNative(_)");
    setup = now_ns() - t0;
    free(src);

    /* Game.score("Ada", 30) succeeds; Game.score("Bob", 0) aborts. */
    wrenEnsureSlots(vm, 3);
    wrenSetSlotHandle(vm, 0, game);
    wrenSetSlotString(vm, 1, "Ada");
    wrenSetSlotDouble(vm, 2, 30);
    if (wrenCall(vm, score) != WREN_RESULT_SUCCESS) return fail(vm);
    printf("score: %.0f\n", wrenGetSlotDouble(vm, 0));
    wrenEnsureSlots(vm, 3);
    wrenSetSlotHandle(vm, 0, game);
    wrenSetSlotString(vm, 1, "Bob");
    wrenSetSlotDouble(vm, 2, 0);
    if (wrenCall(vm, score) != WREN_RESULT_RUNTIME_ERROR) return fail(vm);
    printf("error: %s\n", last_error);

    t0 = now_ns();
    for (i = 0; i < CALLS; i++) {
        wrenEnsureSlots(vm, 2);
        wrenSetSlotHandle(vm, 0, game);
        wrenSetSlotDouble(vm, 1, x);
        if (wrenCall(vm, inc) != WREN_RESULT_SUCCESS) return fail(vm);
        x = wrenGetSlotDouble(vm, 0);
    }
    to_script = now_ns() - t0;

    t0 = now_ns();
    wrenEnsureSlots(vm, 2);
    wrenSetSlotHandle(vm, 0, game);
    wrenSetSlotDouble(vm, 1, CALLS);
    if (wrenCall(vm, sum_native) != WREN_RESULT_SUCCESS) return fail(vm);
    total = wrenGetSlotDouble(vm, 0);
    to_c = now_ns() - t0;

    printf("calls: %.0f %.0f\n", x, total);
    report_times(setup, to_script, to_c);
    wrenReleaseHandle(vm, game);
    wrenReleaseHandle(vm, score);
    wrenReleaseHandle(vm, inc);
    wrenReleaseHandle(vm, sum_native);
    wrenFreeVM(vm);
    return 0;
}
