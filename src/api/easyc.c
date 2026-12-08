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

static const char ec_seed_anchor = 0;

/* A 64-bit finalizer (splitmix64), to spread a seed over the hash key. */
static uint64_t ec_mix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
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
    S->gc_stress = cfg.gc_stress != 0;
    {
        /* Without a seed from the host, mix addresses: the state's, the
         * stack's and the code's (all vary with address space layout
         * randomization where the platform has it). */
        uint64_t seed = cfg.hash_seed;
        if (!seed)
            seed = (uint64_t)(uintptr_t)S ^ ((uint64_t)(uintptr_t)&cfg << 17) ^
                   ((uint64_t)(uintptr_t)&ec_seed_anchor << 31) ^ 0x6a09e667f3bcc909ull;
        S->hash_key[0] = ec_mix64(seed);
        S->hash_key[1] = ec_mix64(seed ^ 0x9e3779b97f4a7c15ull);
    }
    S->debug_info = cfg.debug_info != 0;
    S->interrupted = 0;
    if (cfg.nsearch_paths) {
        size_t i;
        S->search_paths = (char **)ec_mem_alloc(&S->alloc, cfg.nsearch_paths * sizeof(char *));
        if (!S->search_paths || !cfg.search_paths) {
            ec_free(S);
            return NULL;
        }
        memset(S->search_paths, 0, cfg.nsearch_paths * sizeof(char *));
        S->nsearch_paths = cfg.nsearch_paths;
        for (i = 0; i < cfg.nsearch_paths; i++) {
            S->search_paths[i] =
                ec_mem_strdup(&S->alloc, cfg.search_paths[i] ? cfg.search_paths[i] : ".");
            if (!S->search_paths[i]) {
                ec_free(S);
                return NULL;
            }
        }
    }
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
    if (S->search_paths) {
        size_t i;
        for (i = 0; i < S->nsearch_paths; i++) ec_mem_free_str(&S->alloc, S->search_paths[i]);
        ec_mem_free(&S->alloc, S->search_paths, S->nsearch_paths * sizeof(char *));
    }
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

ec_Status ec_init_module(ec_State *S, ec_Module *m) {
    ec_Status st;
    if (!S || !m) return EC_ERR_ARG;
    if (S->in_native) {
        ec_diag_add(&S->diags, EC_SEV_ERROR, m->file, 0, 0, 0, 0,
                    "ec_init_module cannot be used inside a native function");
        return EC_ERR_ARG;
    }
    if (ec_suspended_check(S, m->file, "ec_init_module")) return EC_ERR_ARG;
    st = ec_vm_init(S, m);
    if (st == EC_YIELD) {
        S->susp = SUSP_MAIN;
        S->susp_exit = NULL;
    }
    return st;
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
        /* A script without main: its top-level code is the program (it runs
         * when the file is initialized), and it exits with status 0. */
        return ec_init_module(S, m);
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
