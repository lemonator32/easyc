/*
 * alloc.h - limit-tracking allocator.
 *
 * All library memory goes through an ec_Alloc. It forwards to the host's
 * ec_AllocFn and keeps a running total of live bytes, refusing any request
 * that would push the total above `limit`. Frees must pass the block's size
 * (sized deallocation), so no per-block header is needed.
 */
#ifndef EC_CORE_ALLOC_H
#define EC_CORE_ALLOC_H

#include "easyc.h"

#include <stddef.h>

typedef struct ec_Alloc {
    ec_AllocFn func;
    void      *ud;
    size_t     limit;     /* 0 = unlimited */
    size_t     used;      /* live bytes */
    size_t     peak;      /* high-water mark of used */
    int        limit_hit; /* set when a request was refused because of limit */
} ec_Alloc;

/* func == NULL selects the C runtime allocator. */
void ec_alloc_init(ec_Alloc *A, ec_AllocFn func, void *ud, size_t limit);

/* Returns NULL on failure (and for n == 0). */
void *ec_mem_alloc(ec_Alloc *A, size_t n);

/* Resize p from old_n to new_n bytes. new_n == 0 frees. On failure returns
 * NULL and p is still valid with its old size. */
void *ec_mem_realloc(ec_Alloc *A, void *p, size_t old_n, size_t new_n);

void ec_mem_free(ec_Alloc *A, void *p, size_t n);

/* Array helpers: fail (return NULL) if count * elem_size overflows. */
void *ec_mem_alloc_array(ec_Alloc *A, size_t count, size_t elem_size);
void *ec_mem_realloc_array(ec_Alloc *A, void *p, size_t old_count, size_t new_count,
                           size_t elem_size);

/* NUL-terminated string copies; free with ec_mem_free_str. */
char *ec_mem_strdup(ec_Alloc *A, const char *s);
char *ec_mem_strndup(ec_Alloc *A, const char *s, size_t n);
void  ec_mem_free_str(ec_Alloc *A, char *s);

#endif /* EC_CORE_ALLOC_H */
