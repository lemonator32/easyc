/*
 * debug.c - the debugging API (easyc.h, "Debugging"): the hook, and
 * inspecting the frames and local variables of a stopped run. The events
 * themselves are raised by the interpreter (vm/vm.c).
 */
#include "api/state.h"
#include "vm/module.h"
#include "vm/object.h"
#include "vm/vm.h"

#include <string.h>

void ec_set_debug_hook(ec_State *S, ec_DebugHook hook, void *ud) {
    size_t i;
    if (!S) return;
    if (hook && !S->debug_hook) {
        /* Frames that ran without a hook did not track their lines. */
        for (i = 0; i < S->nframes; i++) S->frames[i].dline = 0;
        S->debug_frame = (size_t)-1;
    }
    S->debug_hook = hook;
    S->debug_ud = hook ? ud : NULL;
    S->debug_resume = 0;
}

size_t ec_debug_depth(const ec_State *S) {
    return S ? S->nframes : 0;
}

/* The frame `level` counts from the innermost, and the pc it is at. */
static const ec_Frame *frame_at(const ec_State *S, size_t level, uint32_t *pc) {
    const ec_Frame *f;
    if (!S || level >= S->nframes) return NULL;
    f = &S->frames[S->nframes - 1 - level];
    /* The innermost frame's pc is where it stopped (vm/vm.c call_hook, or
     * where it yielded); the others' are resume points after a call. */
    if (level == 0) *pc = f->pc;
    else *pc = f->pc ? f->pc - 1 : 0;
    if (f->fn->ncode && *pc >= f->fn->ncode) *pc = f->fn->ncode - 1;
    return f;
}

static int in_scope(const ec_LocalVar *l, uint32_t pc) {
    return pc >= l->start && pc < l->end;
}

ec_Status ec_debug_frame(const ec_State *S, size_t level, ec_FrameInfo *out) {
    uint32_t pc = 0, i;
    const ec_Frame *f = frame_at(S, level, &pc);
    if (!f || !out) return EC_ERR_ARG;
    memset(out, 0, sizeof *out);
    out->function = ec_func_display_name(f->fn);
    out->file = f->mod->file;
    if (f->fn->ncode) {
        out->line = f->fn->lines[pc];
        out->col = f->fn->cols[pc];
    }
    for (i = 0; i < f->fn->nlocals; i++)
        if (in_scope(&f->fn->locals[i], pc)) out->nlocals++;
    if (f->mod->globals) out->nglobals = f->mod->ngvars;
    return EC_OK;
}

/* Format variable l, whose storage starts at v, into S->debug_buf. */
static ec_Status describe_var(ec_State *S, const ec_LocalVar *l, const ec_Value *v,
                              ec_LocalInfo *out) {
    size_t k, start;
    int err = 0;
    if (l->boxed) {
        const ec_Dyn *box = (const ec_Dyn *)v->ref;
        if (!box) return EC_ERR_ARG; /* not boxed yet */
        v = box->data;
    }
    /* "TYPE\nVALUE" from vm/show.c, copied: S->scratch is shared. */
    S->scratch.count = 0;
    if (ec_show_value(S, l->desc, v) != 0) {
        S->scratch.count = 0;
        return EC_ERR_MEMORY;
    }
    S->debug_buf.count = 0;
    EC_VEC_RESERVE(&S->alloc, &S->debug_buf, S->scratch.count + 1, &err);
    if (err) {
        S->scratch.count = 0;
        return EC_ERR_MEMORY;
    }
    if (S->scratch.count) memcpy(S->debug_buf.items, S->scratch.items, S->scratch.count);
    S->debug_buf.count = S->scratch.count;
    S->debug_buf.items[S->debug_buf.count] = '\0';
    S->scratch.count = 0;
    for (k = 0; k < S->debug_buf.count && S->debug_buf.items[k] != '\n'; k++) {
    }
    start = k < S->debug_buf.count ? k + 1 : k;
    S->debug_buf.items[k] = '\0'; /* ends the type name; the value is NUL-terminated */
    out->name = l->name;
    out->type = S->debug_buf.items;
    out->value = S->debug_buf.items + start;
    out->value_len = S->debug_buf.count - start;
    return EC_OK;
}

ec_Status ec_debug_local(ec_State *S, size_t level, uint32_t index, ec_LocalInfo *out) {
    uint32_t pc = 0, i, seen = 0;
    const ec_Frame *f = frame_at(S, level, &pc);
    if (!f || !out) return EC_ERR_ARG;
    memset(out, 0, sizeof *out);
    for (i = 0; i < f->fn->nlocals; i++) {
        const ec_LocalVar *l = &f->fn->locals[i];
        if (in_scope(l, pc) && seen++ == index)
            return describe_var(S, l, S->stack + f->base + l->slot, out);
    }
    return EC_ERR_ARG;
}

ec_Status ec_debug_global(ec_State *S, size_t level, uint32_t index, ec_LocalInfo *out) {
    uint32_t pc = 0;
    const ec_Frame *f = frame_at(S, level, &pc);
    const ec_Module *m;
    if (!f || !out) return EC_ERR_ARG;
    memset(out, 0, sizeof *out);
    m = f->mod;
    if (index >= m->ngvars || !m->globals) return EC_ERR_ARG;
    return describe_var(S, &m->gvars[index], m->globals + m->gvars[index].slot, out);
}

const char *ec_debug_source(const ec_State *S, const char *file, size_t *len) {
    const ec_Module *m;
    if (len) *len = 0;
    if (!S || !file) return NULL;
    for (m = S->modules; m; m = m->next) {
        if (m->layered || strcmp(m->file, file) != 0 || !m->src) continue;
        if (len) *len = m->srclen;
        return m->src;
    }
    return NULL;
}

uint32_t ec_debug_function_line(const ec_State *S, const char *name, const char **file) {
    const ec_Module *m;
    if (file) *file = NULL;
    if (!S || !name) return 0;
    for (m = S->modules; m; m = m->next) {
        uint32_t i;
        if (m->layered) continue;
        for (i = 0; i < m->nfuncs; i++) {
            const ec_Func *fn = &m->funcs[i];
            if ((int32_t)i == m->init_index || strcmp(fn->name, name) != 0 || !fn->ncode)
                continue;
            if (file) *file = m->file;
            return fn->lines[0];
        }
    }
    return 0;
}

/* Does the loaded file name `have` match `want`: equal, or ending in "/want"
 * (either separator)? */
static int file_matches(const char *have, const char *want) {
    size_t hn = strlen(have), wn = strlen(want);
    if (hn == wn) return strcmp(have, want) == 0;
    if (hn < wn || wn == 0) return 0;
    if (strcmp(have + hn - wn, want) != 0) return 0;
    return have[hn - wn - 1] == '/' || have[hn - wn - 1] == '\\';
}

uint32_t ec_debug_code_line(const ec_State *S, const char *file, uint32_t line,
                            const char **matched) {
    const ec_Module *m;
    const char *best_file = NULL;
    uint32_t best = 0;
    if (matched) *matched = NULL;
    if (!S || !file) return 0;
    /* Exact names first, so "a.ec" does not pick "lib/a.ec" over "a.ec". */
    for (m = S->modules; m && !best_file; m = m->next)
        if (!m->layered && strcmp(m->file, file) == 0) best_file = m->file;
    for (m = S->modules; m && !best_file; m = m->next)
        if (!m->layered && file_matches(m->file, file)) best_file = m->file;
    if (!best_file) return 0;
    for (m = S->modules; m; m = m->next) {
        uint32_t fi, pc;
        if (strcmp(m->file, best_file) != 0) continue;
        for (fi = 0; fi < m->nfuncs; fi++) {
            const ec_Func *fn = &m->funcs[fi];
            for (pc = 0; pc < fn->ncode; pc++) {
                uint32_t l = fn->lines[pc];
                if (l >= line && l && (!best || l < best)) best = l;
            }
        }
    }
    if (best && matched) *matched = best_file;
    return best;
}
