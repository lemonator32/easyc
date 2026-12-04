#include "core/arena.h"

#include "core/ckd.h"

#include <string.h>

struct ec_ArenaChunk {
    ec_ArenaChunk *next;
    size_t         size; /* usable bytes after the header */
    size_t         used;
};

#define EC_ARENA_ALIGN 8u
#define EC_ARENA_MIN_CHUNK 8192u
#define EC_ARENA_HEADER \
    ((sizeof(ec_ArenaChunk) + EC_ARENA_ALIGN - 1) & ~(size_t)(EC_ARENA_ALIGN - 1))

void ec_arena_init(ec_Arena *Ar, ec_Alloc *A) {
    Ar->A = A;
    Ar->head = NULL;
    Ar->oom = 0;
}

void ec_arena_free(ec_Arena *Ar) {
    ec_ArenaChunk *c = Ar->head;
    while (c) {
        ec_ArenaChunk *next = c->next;
        ec_mem_free(Ar->A, c, EC_ARENA_HEADER + c->size);
        c = next;
    }
    Ar->head = NULL;
}

void *ec_arena_alloc(ec_Arena *Ar, size_t n) {
    ec_ArenaChunk *c = Ar->head;
    size_t need, total;
    char *p;

    if (n == 0) n = 1;
    if (ec_ckd_add_size(&need, n, EC_ARENA_ALIGN - 1)) goto fail;
    need &= ~(size_t)(EC_ARENA_ALIGN - 1);

    if (!c || c->size - c->used < need) {
        size_t size = need > EC_ARENA_MIN_CHUNK ? need : EC_ARENA_MIN_CHUNK;
        if (c && c->size * 2 > size && c->size < (size_t)1 << 20) size = c->size * 2;
        if (ec_ckd_add_size(&total, EC_ARENA_HEADER, size)) goto fail;
        c = (ec_ArenaChunk *)ec_mem_alloc(Ar->A, total);
        if (!c) goto fail;
        c->size = size;
        c->used = 0;
        c->next = Ar->head;
        Ar->head = c;
    }
    p = (char *)c + EC_ARENA_HEADER + c->used;
    c->used += need;
    memset(p, 0, n);
    return p;

fail:
    Ar->oom = 1;
    return NULL;
}

void *ec_arena_dup(ec_Arena *Ar, const void *p, size_t n) {
    void *d = ec_arena_alloc(Ar, n);
    if (d && n) memcpy(d, p, n);
    return d;
}

char *ec_arena_strndup(ec_Arena *Ar, const char *s, size_t n) {
    char *d;
    size_t total;
    if (ec_ckd_add_size(&total, n, 1)) {
        Ar->oom = 1;
        return NULL;
    }
    d = (char *)ec_arena_alloc(Ar, total);
    if (d && n) memcpy(d, s, n);
    return d;
}
