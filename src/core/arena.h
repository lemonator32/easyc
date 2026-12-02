/*
 * arena.h - bump allocator for data that lives as long as a module (AST,
 * decoded literals). Chunks come from an ec_Alloc, so they count against
 * the state's memory limit.
 */
#ifndef EC_CORE_ARENA_H
#define EC_CORE_ARENA_H

#include "core/alloc.h"

#include <stddef.h>

typedef struct ec_ArenaChunk ec_ArenaChunk;

typedef struct ec_Arena {
    ec_Alloc      *A;
    ec_ArenaChunk *head;
} ec_Arena;

void ec_arena_init(ec_Arena *ar, ec_Alloc *A);

/* Zeroed, 8-byte aligned memory. Returns NULL when out of memory. */
void *ec_arena_alloc(ec_Arena *ar, size_t n);

/* NUL-terminated copy of s[0..n). */
char *ec_arena_strndup(ec_Arena *ar, const char *s, size_t n);

void ec_arena_free(ec_Arena *ar);

#endif /* EC_CORE_ARENA_H */
