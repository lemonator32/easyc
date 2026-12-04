/*
 * easyc.c - implementation of the public API in include/easyc.h.
 */
#include "api/embed.h"
#include "api/state.h"
#include "compile/compile.h"
#include "front/parser.h"
#include "sema/check.h"
#include "vm/stdlib.h"
#include "vm/vm.h"

#include <string.h>

const char *ec_version(void) {
    return EC_VERSION_STRING;
}

const char *ec_status_name(ec_Status status) {
    switch (status) {
    case EC_OK: return "EC_OK";
    case EC_ERR_LOAD: return "EC_ERR_LOAD";
    case EC_ERR_RUNTIME: return "EC_ERR_RUNTIME";
    case EC_ERR_MEMORY: return "EC_ERR_MEMORY";
    case EC_ERR_LIMIT: return "EC_ERR_LIMIT";
    case EC_ERR_ARG: return "EC_ERR_ARG";
    case EC_YIELD: return "EC_YIELD";
    case EC_INCOMPLETE: return "EC_INCOMPLETE";
    }
    return "EC_UNKNOWN";
}

void ec_config_init(ec_Config *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof *cfg);
    cfg->struct_size = sizeof *cfg;
    cfg->limit_mode = EC_LIMIT_ERROR;
}

ec_State *ec_new(const ec_Config *user) {
    ec_Config cfg;
    ec_Alloc A;
    ec_State *S;

    ec_config_init(&cfg);
    if (user) {
        /* Hosts built against an older header pass a smaller struct; fields
         * they don't know about keep their defaults. */
        size_t n = user->struct_size;
        if (n < sizeof user->struct_size) return NULL;
        if (n > sizeof cfg) n = sizeof cfg;
        memcpy(&cfg, user, n);
        cfg.struct_size = sizeof cfg;
    }

    ec_alloc_init(&A, cfg.alloc, cfg.alloc_ud, cfg.memory_limit);
    S = (ec_State *)ec_mem_alloc(&A, sizeof *S);
    if (!S) return NULL;
    memset(S, 0, sizeof *S);

    S->alloc = A;
    ec_diag_init(&S->diags, &S->alloc);
    S->out = cfg.out;
    S->err = cfg.err;
    S->io_ud = cfg.io_ud;
    S->instruction_limit = cfg.instruction_limit;
    S->limit_mode = cfg.limit_mode;
    S->read_file = cfg.read_file;
    S->free_file = cfg.free_file;
    S->file_ud = cfg.file_ud;
    S->interrupted = 0;
    return S;
}

void ec_free(ec_State *S) {
    ec_Alloc A;
    if (!S) return;
    while (S->modules) {
        ec_Module *next = S->modules->next;
        ec_module_free(S, S->modules);
        S->modules = next;
    }
    ec_heap_free_all(S);
    ec_embed_free(S);
    ec_vm_free(S);
    ec_diag_free(&S->diags);
    A = S->alloc; /* S lives inside its own allocator; copy before freeing */
    ec_mem_free(&A, S, sizeof *S);
}

size_t ec_memory_used(const ec_State *S) {
    return S ? S->alloc.used : 0;
}

size_t ec_memory_peak(const ec_State *S) {
    return S ? S->alloc.peak : 0;
}

void ec_interrupt(ec_State *S) {
    if (S) S->interrupted = 1;
}

void ec_collect_garbage(ec_State *S) {
    /* Not while a script runs or is suspended: its frames are only scanned
     * conservatively, which is safe only between instructions. (A
     * suspended run is between instructions, so collecting is safe then.) */
    if (S && (!S->nframes || (S->susp != SUSP_NONE && !S->in_native))) ec_gc_collect(S);
}

size_t ec_gc_count(const ec_State *S) {
    return S ? S->gc_count : 0;
}

ec_Status ec_set_args(ec_State *S, int argc, const char *const *argv) {
    if (!S || argc < 0 || (argc && !argv)) return EC_ERR_ARG;
    S->argc = argc;
    S->argv = argv;
    return EC_OK;
}

/* The slice value for main's args: a new array of strings. */
static int make_args(ec_State *S, ec_Value out[3]) {
    int too_big = 0, i;
    ec_Dyn *d = ec_dyn_new_len(S, 1, &ec_layout_string, (uint64_t)S->argc, &too_big);
    if (!d) return -1;
    out[0].ref = d;
    out[1].i = 0;
    out[2].i = S->argc;
    for (i = 0; i < S->argc; i++) {
        const char *a = S->argv[i] ? S->argv[i] : "";
        size_t n = strlen(a);
        ec_String *str = n ? ec_str_new(S, a, n) : NULL;
        if (n && !str) return -1;
        d->data[i].ref = str;
    }
    return 0;
}

const ec_Diagnostic *ec_diagnostics(const ec_State *S, size_t *count) {
    if (!S) {
        if (count) *count = 0;
        return NULL;
    }
    if (count) *count = S->diags.count;
    return S->diags.items;
}

void ec_clear_diagnostics(ec_State *S) {
    if (S) ec_diag_clear(&S->diags);
}

size_t ec_diagnostic_format(const ec_Diagnostic *d, const char *src, size_t src_len,
                            unsigned flags, char *buf, size_t buf_size) {
    if (!d) {
        if (buf && buf_size) buf[0] = '\0';
        return 0;
    }
    return ec_diag_format(d, src, src_len, flags, buf, buf_size);
}

ec_Status ec_load(ec_State *S, const char *name, const char *src, size_t len, ec_Module **out) {
    ec_Arena arena;
    ec_Interns interns;
    ec_Ast ast;
    ec_Ast prelude;
    ec_Module *m = NULL;
    ec_Status st = EC_OK;
    size_t errors_before;

    if (out) *out = NULL;
    if (!S || (!src && len)) return EC_ERR_ARG;
    if (!name) name = "<input>";
    if (!src) src = "";

    errors_before = S->diags.error_count;
    S->alloc.limit_hit = 0;
    ec_arena_init(&arena, &S->alloc);
    ec_interns_init(&interns, &arena);

    /* The host's declarations (types, constants, native functions) come
     * first, as if the script began with them. */
    if (ec_parse_host_decls(S, &arena, &interns, &prelude) == 0 && !arena.oom &&
        ec_parse(&arena, &interns, &S->diags, name, src, len, &prelude, &ast) == 0 &&
        !arena.oom) {
        if (prelude.ndecls) {
            ec_Decl **all = (ec_Decl **)ec_arena_alloc(
                &arena, (prelude.ndecls + ast.ndecls) * sizeof *all);
            if (all) {
                memcpy(all, prelude.decls, prelude.ndecls * sizeof *all);
                if (ast.ndecls) memcpy(all + prelude.ndecls, ast.decls, ast.ndecls * sizeof *all);
                ast.decls = all;
                ast.ndecls += prelude.ndecls;
            }
        }
        if (!arena.oom && ec_check(&arena, &interns, &S->diags, &ast) == 0 && !arena.oom) {
            if (ec_compile(S, &ast, &m) != 0) m = NULL;
        }
    }
    if (arena.oom || (!m && S->alloc.limit_hit)) {
        st = EC_ERR_MEMORY;
    } else if (!m || S->diags.error_count > errors_before) {
        st = EC_ERR_LOAD;
    }

    ec_interns_free(&interns);
    ec_arena_free(&arena);

    if (st != EC_OK) {
        if (m) ec_module_free(S, m);
        if (st == EC_ERR_MEMORY)
            ec_diag_add(&S->diags, EC_SEV_ERROR, name, 0, 0, 0, 0,
                        "out of memory while loading (memory limit exceeded)");
        return st;
    }
    m->next = S->modules;
    S->modules = m;
    if (out) *out = m;
    return EC_OK;
}

ec_Status ec_run_main(ec_State *S, ec_Module *m, int *exit_code) {
    ec_Value result;
    ec_Status st;
    if (exit_code) *exit_code = 0;
    if (!S || !m) return EC_ERR_ARG;
    if (S->in_native) {
        ec_diag_add(&S->diags, EC_SEV_ERROR, m->file, 0, 0, 0, 0,
                    "ec_run_main cannot be used inside a native function");
        return EC_ERR_ARG;
    }
    if (ec_suspended_check(S, m->file, "ec_run_main")) return EC_ERR_ARG;
    if (m->main_index < 0) {
        ec_diag_add(&S->diags, EC_SEV_ERROR, m->file, 0, 0, 0, 0,
                    "program has no 'int main()' function");
        return EC_ERR_RUNTIME;
    }
    result.u = 0;
    if (m->funcs[m->main_index].param_slots == 3) {
        /* No collection can happen before the VM copies args to its stack. */
        ec_Value args[3];
        if (make_args(S, args) != 0) {
            ec_diag_add(&S->diags, EC_SEV_ERROR, m->file, 0, 0, 0, 0,
                        "out of memory (memory limit exceeded)");
            return EC_ERR_MEMORY;
        }
        st = ec_vm_run(S, m, (uint32_t)m->main_index, args, 3, &result, 1);
    } else {
        st = ec_vm_run(S, m, (uint32_t)m->main_index, NULL, 0, &result, 1);
    }
    if (st == EC_OK && exit_code) *exit_code = (int)result.i;
    if (st == EC_YIELD) {
        S->susp = SUSP_MAIN;
        S->susp_exit = exit_code;
    }
    return st;
}
