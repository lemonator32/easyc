#include "core/arena.h"

#include "core/ckd.h"

#include <string.h>

#define ARENA_ALIGN ((size_t)8)
#define ARENA_CHUNK ((size_t)16384)

struct ec_ArenaChunk {
    ec_ArenaChunk *next;
    size_t         size; /* total bytes, header included */
    size_t         used; /* bytes used, header included */
};

static size_t header_size(void) {
    return (sizeof(ec_ArenaChunk) + ARENA_ALIGN - 1) & ~(ARENA_ALIGN - 1);
}

void ec_arena_init(ec_Arena *ar, ec_Alloc *A) {
    ar->A = A;
    ar->head = NULL;
}

void *ec_arena_alloc(ec_Arena *ar, size_t n) {
    ec_ArenaChunk *c = ar->head;
    size_t need;
    char *p;

    if (n == 0) n = 1;
    if (ec_ckd_add_size(&need, n, ARENA_ALIGN - 1)) return NULL;
    need &= ~(ARENA_ALIGN - 1);

    if (!c || c->size - c->used < need) {
        size_t body = need > ARENA_CHUNK ? need : ARENA_CHUNK;
        size_t size;
        if (ec_ckd_add_size(&size, header_size(), body)) return NULL;
        c = (ec_ArenaChunk *)ec_mem_alloc(ar->A, size);
        if (!c) return NULL;
        c->size = size;
        c->used = header_size();
        if (ar->head && need > ARENA_CHUNK) {
            /* Oversized block: keep it behind the head so the head's free
             * space stays available for small allocations. */
            c->next = ar->head->next;
            ar->head->next = c;
        } else {
            c->next = ar->head;
            ar->head = c;
        }
    }

    p = (char *)c + c->used;
    c->used += need;
    memset(p, 0, n);
    return p;
}

char *ec_arena_strndup(ec_Arena *ar, const char *s, size_t n) {
    size_t total;
    char *d;
    if (ec_ckd_add_size(&total, n, 1)) return NULL;
    d = (char *)ec_arena_alloc(ar, total);
    if (!d) return NULL;
    if (n) memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

void ec_arena_free(ec_Arena *ar) {
    ec_ArenaChunk *c = ar->head;
    while (c) {
        ec_ArenaChunk *next = c->next;
        ec_mem_free(ar->A, c, c->size);
        c = next;
    }
    ar->head = NULL;
}
