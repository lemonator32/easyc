/*
 * arena.h - bump allocator for data that is freed all at once (ASTs, types,
 * compiled programs). Built on ec_Alloc, so it counts against memory_limit.
 *
 * Allocation failure returns NULL and sets `oom`; callers treat NULL like any
 * other error and check `oom` at the end of a phase (no longjmp).
 */
#ifndef EC_CORE_ARENA_H
#define EC_CORE_ARENA_H

#include "core/alloc.h"

#include <stddef.h>

typedef struct ec_ArenaChunk ec_ArenaChunk;

typedef struct ec_Arena {
    ec_Alloc      *A;
    ec_ArenaChunk *head;
    int            oom;
} ec_Arena;

void  ec_arena_init(ec_Arena *Ar, ec_Alloc *A);
void  ec_arena_free(ec_Arena *Ar);
void *ec_arena_alloc(ec_Arena *Ar, size_t n); /* zeroed, aligned to 8 */
void *ec_arena_dup(ec_Arena *Ar, const void *p, size_t n);
char *ec_arena_strndup(ec_Arena *Ar, const char *s, size_t n);

#endif /* EC_CORE_ARENA_H */
