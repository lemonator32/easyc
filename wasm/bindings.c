/*
 * bindings.c - the C side of the JavaScript package (wasm/easyc.mjs).
 *
 * Most of easyc.h is exported to JavaScript as it is. This file adds what
 * JavaScript cannot do itself: C callbacks that forward output, file reads
 * and native function calls to JavaScript (each EasyC state has a numeric
 * host id that indexes Module.ecHosts), and wrappers for the calls that take
 * C structs, out-parameters or varargs.
 *
 * easyc.mjs reads ec_Diagnostic, ec_ErrorInfo and ec_EvalResult directly
 * from memory; the asserts below pin their wasm32 layouts.
 */
#include "easyc.h"

#include <emscripten.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(void *) == 4, "the JavaScript side assumes wasm32");
_Static_assert(offsetof(ec_Diagnostic, file) == 4 && offsetof(ec_Diagnostic, line) == 8 &&
                   offsetof(ec_Diagnostic, end_col) == 20 &&
                   offsetof(ec_Diagnostic, message) == 24 && sizeof(ec_Diagnostic) == 28,
               "ec_Diagnostic layout changed: update easyc.mjs");
_Static_assert(offsetof(ec_ErrorInfo, message) == 4 && offsetof(ec_ErrorInfo, code) == 8 &&
                   offsetof(ec_ErrorInfo, trace) == 12 && offsetof(ec_ErrorInfo, file) == 16 &&
                   offsetof(ec_ErrorInfo, line) == 20 && offsetof(ec_ErrorInfo, col) == 24,
               "ec_ErrorInfo layout changed: update easyc.mjs");
_Static_assert(offsetof(ec_EvalResult, type) == 4 && offsetof(ec_EvalResult, value) == 8 &&
                   offsetof(ec_EvalResult, value_len) == 12 && sizeof(ec_EvalResult) == 16,
               "ec_EvalResult layout changed: update easyc.mjs");

/* Streams for ecjs_write: 1 print output, 2 error traces, 3 captured text
 * (disassembly). */
EM_JS(void, ecjs_write, (int host, int stream, const char *data, size_t len), {
    var h = Module.ecHosts[host];
    if (h) h.write(stream, data, len);
})

/* Returns a malloc'd buffer with the file's UTF-8 text (and its length in
 * *len), or 0 if there is no such file. */
EM_JS(char *, ecjs_read_file, (int host, const char *path, size_t *len), {
    var h = Module.ecHosts[host];
    var text = h ? h.readFile(UTF8ToString(path)) : null;
    if (text === null || text === undefined) return 0;
    var n = lengthBytesUTF8(text);
    var p = _malloc(n + 1);
    if (!p) return 0;
    stringToUTF8(text, p, n + 1);
    HEAPU32[len >> 2] = n;
    return p;
})

/* Runs the JavaScript native function `id` of the state's host; returns an
 * ec_Status. */
EM_JS(int, ecjs_call_native, (int host, int id), {
    var h = Module.ecHosts[host];
    return h ? h.callNative(id) : 5 /* EC_ERR_ARG */;
})

static int host_of(void *ud) {
    return (int)(intptr_t)ud;
}

static void write_out(void *ud, const char *data, size_t len) {
    ecjs_write(host_of(ud), 1, data, len);
}

static void write_err(void *ud, const char *data, size_t len) {
    ecjs_write(host_of(ud), 2, data, len);
}

static void write_capture(void *ud, const char *data, size_t len) {
    ecjs_write(host_of(ud), 3, data, len);
}

static int read_file(void *ud, const char *path, char **data, size_t *len) {
    char *p = ecjs_read_file(host_of(ud), path, len);
    if (!p) return 1;
    *data = p;
    return 0;
}

static void free_file(void *ud, char *data, size_t len) {
    (void)ud;
    (void)len;
    free(data);
}

/* Native functions registered from JavaScript: ud packs the host id and the
 * function's index in that host's table. */
#define NATIVE_ID_BITS 20

static ec_Status call_native(ec_State *S, void *ud) {
    uintptr_t v = (uintptr_t)ud;
    (void)S;
    return (ec_Status)ecjs_call_native((int)(v >> NATIVE_ID_BITS),
                                       (int)(v & ((1u << NATIVE_ID_BITS) - 1)));
}

/* Create a state whose output, file reads and natives go to JavaScript host
 * `host`. Limits are doubles so JavaScript can pass plain numbers. search
 * holds the import search paths, separated by '\n' (NULL or "" for none).
 * flags: 1 = yield at the instruction limit, 2 = read files through the
 * host, 4 = gc_stress. */
EMSCRIPTEN_KEEPALIVE
ec_State *ecw_new(int host, double memory_limit, double instruction_limit, int flags,
                  const char *search) {
    ec_Config cfg;
    const char *paths[64];
    char *copy = NULL;
    size_t n = 0;
    ec_State *S;

    ec_config_init(&cfg);
    cfg.memory_limit = memory_limit > 0 ? (size_t)memory_limit : 0;
    cfg.instruction_limit = instruction_limit > 0 ? (uint64_t)instruction_limit : 0;
    cfg.limit_mode = (flags & 1) ? EC_LIMIT_YIELD : EC_LIMIT_ERROR;
    cfg.out = write_out;
    cfg.err = write_err;
    cfg.io_ud = (void *)(intptr_t)host;
    if (flags & 2) {
        cfg.read_file = read_file;
        cfg.free_file = free_file;
        cfg.file_ud = (void *)(intptr_t)host;
    }
    cfg.gc_stress = (flags & 4) != 0;
    if (search && *search) {
        size_t len = strlen(search);
        char *p;
        copy = (char *)malloc(len + 1);
        if (!copy) return NULL;
        memcpy(copy, search, len + 1);
        for (p = copy; p && n < sizeof paths / sizeof *paths;) {
            char *nl = strchr(p, '\n');
            if (nl) *nl = '\0';
            if (*p) paths[n++] = p;
            p = nl ? nl + 1 : NULL;
        }
        cfg.search_paths = paths;
        cfg.nsearch_paths = n;
    }
    S = ec_new(&cfg); /* copies the search paths */
    free(copy);
    return S;
}

EMSCRIPTEN_KEEPALIVE
ec_Status ecw_register_native(ec_State *S, int host, int id, const char *prototype) {
    if (host < 0 || id < 0 || id >= (1 << NATIVE_ID_BITS)) return EC_ERR_ARG;
    return ec_register_native(
        S, prototype, call_native,
        (void *)(((uintptr_t)host << NATIVE_ID_BITS) | (uintptr_t)id));
}

EMSCRIPTEN_KEEPALIVE
ec_Status ecw_throw(ec_State *S, int code, const char *message) {
    return ec_throw(S, code, "%s", message);
}

/* ec_load, with the module stored in *out. */
EMSCRIPTEN_KEEPALIVE
ec_Status ecw_load(ec_State *S, const char *name, const char *src, size_t len,
                   ec_Module **out) {
    return ec_load(S, name, src, len, out);
}

/* Format diagnostic i ("file:line:col: error: message" and, given the
 * source, a snippet) into a malloc'd string the caller frees. */
EMSCRIPTEN_KEEPALIVE
char *ecw_format_diagnostic(ec_State *S, size_t i, const char *src, size_t len,
                            unsigned flags) {
    size_t count, n;
    const ec_Diagnostic *d = ec_diagnostics(S, &count);
    char *buf;
    if (i >= count) return NULL;
    n = ec_diagnostic_format(&d[i], src, len, flags, NULL, 0);
    buf = (char *)malloc(n + 1);
    if (buf) ec_diagnostic_format(&d[i], src, len, flags, buf, n + 1);
    return buf;
}

EMSCRIPTEN_KEEPALIVE
const ec_Diagnostic *ecw_diagnostics(ec_State *S, size_t *count) {
    return ec_diagnostics(S, count);
}

EMSCRIPTEN_KEEPALIVE
ec_Status ecw_session_disassemble(ec_Session *sess, int host, const char *name) {
    return ec_session_disassemble(sess, name, write_capture, (void *)(intptr_t)host);
}

EMSCRIPTEN_KEEPALIVE
ec_Status ecw_disassemble(ec_State *S, const ec_Module *m, int host, const char *func) {
    return ec_disassemble(S, m, func, write_capture, (void *)(intptr_t)host);
}
