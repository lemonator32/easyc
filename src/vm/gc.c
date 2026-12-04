/*
 * gc.c - the garbage collector.
 *
 * Non-moving mark-and-sweep (plan 4.1). Heap objects are traced precisely:
 * every OBJ_DYN carries the layout of its elements, so only slots that hold
 * references are followed.
 *
 * Interpreter frames are untagged 8-byte slots and the register allocator
 * reuses slots for values of different types, so stack slots are scanned
 * conservatively: a slot counts as a reference only if its bits are exactly
 * the address of a live object, which is checked against the object set.
 * A stale or coincidental match can only keep an object alive longer; it can
 * never cause an object to be freed while it is still reachable.
 *
 * Collections happen only between instructions (the VM calls
 * ec_gc_collect at allocation points), when every live reference is in a
 * frame slot, a global, a heap object or a module's constant table.
 */
#include "api/state.h"
#include "vm/module.h"
#include "vm/object.h"

#include <string.h>

#define GC_MIN_HEAP (1u << 20) /* first collection after 1 MiB of heap */

void ec_obj_free(ec_State *S, ec_Obj *o);

static size_t hash_ptr(const void *p) {
    uint64_t x = (uint64_t)(uintptr_t)p;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    return (size_t)x;
}

static void set_insert(const ec_Obj **set, size_t cap, const ec_Obj *o) {
    size_t i = hash_ptr(o) & (cap - 1);
    while (set[i]) i = (i + 1) & (cap - 1);
    set[i] = o;
}

static int set_contains(const ec_State *S, const void *p) {
    size_t i;
    if (!S->objset_cap || !p) return 0;
    i = hash_ptr(p) & (S->objset_cap - 1);
    while (S->objset[i]) {
        if ((const void *)S->objset[i] == p) return 1;
        i = (i + 1) & (S->objset_cap - 1);
    }
    return 0;
}

int ec_gc_track(ec_State *S, ec_Obj *o, ec_ObjKind kind) {
    if ((S->nobjects + 1) * 2 > S->objset_cap) {
        size_t ncap = S->objset_cap ? S->objset_cap * 2 : 1024, i;
        const ec_Obj **ns =
            (const ec_Obj **)ec_mem_alloc_array(&S->alloc, ncap, sizeof *ns);
        if (!ns) return -1;
        memset((void *)ns, 0, ncap * sizeof *ns);
        for (i = 0; i < S->objset_cap; i++)
            if (S->objset[i]) set_insert(ns, ncap, S->objset[i]);
        ec_mem_free(&S->alloc, (void *)S->objset, S->objset_cap * sizeof *S->objset);
        S->objset = ns;
        S->objset_cap = ncap;
    }
    set_insert(S->objset, S->objset_cap, o);
    o->kind = (uint8_t)kind;
    o->marked = 0;
    o->pinned = 0;
    o->chunk = EC_CHUNK_NONE;
    o->next = S->objects;
    S->objects = o;
    S->nobjects++;
    if (!S->gc_next) S->gc_next = GC_MIN_HEAP;
    return 0;
}

void ec_gc_account(ec_State *S, long long n) {
    if (n < 0 && (size_t)-n > S->heap_bytes) S->heap_bytes = 0;
    else S->heap_bytes = (size_t)((long long)S->heap_bytes + n);
}

/* ---- marking ---------------------------------------------------------------------- */

static void mark(ec_State *S, ec_Obj *o) {
    if (!o || o->marked) return;
    o->marked = 1;
    /* Capacity was reserved for every object before marking began. */
    S->gray.items[S->gray.count++] = o;
}

static void mark_slots(ec_State *S, const ec_Value *v, const ec_Layout *L) {
    uint32_t i;
    for (i = 0; i < L->nslots; i++)
        if (ec_lk_is_ref(L->slots[i].kind) && v[i].ref) mark(S, (ec_Obj *)v[i].ref);
}

static void trace(ec_State *S, ec_Obj *o) {
    if (o->kind == OBJ_DYN) {
        const ec_Dyn *d = (const ec_Dyn *)o;
        uint32_t i;
        if (!d->lay) return;
        for (i = 0; i < d->len; i++) mark_slots(S, d->data + (size_t)i * d->esz, d->lay);
    } else if (o->kind == OBJ_ARENA) {
        const ec_ArenaObj *a = (const ec_ArenaObj *)o;
        uint32_t i;
        for (i = 0; i < a->nchunks; i++) mark(S, &a->chunks[i]->obj);
    } else if (o->kind == OBJ_MAP) {
        const ec_Map *m = (const ec_Map *)o;
        if (m->ents) mark(S, &m->ents->obj);
    }
    /* strings and byte buffers hold no references */
}

static void mark_stack(ec_State *S) {
    size_t i, end;
    const ec_Frame *top;
    if (!S->nframes) return;
    top = &S->frames[S->nframes - 1];
    end = top->base + top->fn->frame_size;
    if (end > S->stack_cap) end = S->stack_cap;
    for (i = 0; i < end; i++) {
        void *p = S->stack[i].ref;
        if (set_contains(S, p)) mark(S, (ec_Obj *)p);
    }
}

/* Values the host holds: on the value stack and in references. */
static void mark_hostval(ec_State *S, const ec_HostVal *hv) {
    switch (hv->type) {
    case EC_TYPE_STRING: case EC_TYPE_BYTES: case EC_TYPE_STRUCT: case EC_TYPE_POINTER: case EC_TYPE_HANDLE:
        if (hv->v.ref) mark(S, (ec_Obj *)hv->v.ref);
        break;
    default: /* scalars; functions live in their module */
        break;
    }
}

void ec_gc_collect(ec_State *S) {
    ec_Obj **link, *o;
    const ec_Module *m;
    size_t i, live = 0;

    S->gc_force = 0;
    /* Reserve the gray stack up front: marking must not allocate. If that
     * fails, skip this collection; the allocation that follows will then
     * report out of memory. */
    {
        int err = 0;
        EC_VEC_RESERVE(&S->alloc, &S->gray, S->nobjects, &err);
        if (err) return;
    }
    S->gray.count = 0;

    for (m = S->modules; m; m = m->next) {
        if (m->gobj) mark(S, &m->gobj->obj);
    }
    for (o = S->objects; o; o = o->next)
        if (o->pinned) mark(S, o);
    mark_stack(S);
    for (i = 0; i < S->hstack.count; i++) mark_hostval(S, &S->hstack.items[i]);
    {
        const ec_Ref *r;
        for (r = S->refs; r; r = r->next) mark_hostval(S, &r->v);
    }
    if (S->nested_err) {
        mark(S, (ec_Obj *)S->nested_errv[0].ref);
        mark(S, (ec_Obj *)S->nested_errv[2].ref);
    }
    while (S->gray.count) trace(S, S->gray.items[--S->gray.count]);

    /* sweep */
    link = &S->objects;
    while ((o = *link) != NULL) {
        if (o->marked) {
            o->marked = 0;
            link = &o->next;
        } else {
            *link = o->next;
            S->nobjects--;
            ec_obj_free(S, o);
        }
    }
    /* Rebuild the object set in place (capacity only ever shrinks in use). */
    memset((void *)S->objset, 0, S->objset_cap * sizeof *S->objset);
    for (o = S->objects; o; o = o->next) set_insert(S->objset, S->objset_cap, o);

    live = S->heap_bytes;
    S->gc_next = live * 2 > GC_MIN_HEAP ? live * 2 : GC_MIN_HEAP;
    S->gc_count++;
}

void ec_heap_free_all(ec_State *S) {
    ec_Obj *o = S->objects;
    while (o) {
        ec_Obj *next = o->next;
        ec_obj_free(S, o);
        o = next;
    }
    S->objects = NULL;
    S->nobjects = 0;
    ec_mem_free(&S->alloc, (void *)S->objset, S->objset_cap * sizeof *S->objset);
    S->objset = NULL;
    S->objset_cap = 0;
    EC_VEC_FREE(&S->alloc, &S->gray);
}
