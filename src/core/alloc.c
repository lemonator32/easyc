#include "core/alloc.h"

#include "core/ckd.h"

#include <stdlib.h>
#include <string.h>

static void *default_alloc(void *ud, void *ptr, size_t old_size, size_t new_size) {
    (void)ud;
    (void)old_size;
    if (new_size == 0) {
        free(ptr);
        return NULL;
    }
    return realloc(ptr, new_size);
}

void ec_alloc_init(ec_Alloc *A, ec_AllocFn func, void *ud, size_t limit) {
    A->func = func ? func : default_alloc;
    A->ud = func ? ud : NULL;
    A->limit = limit;
    A->used = 0;
    A->peak = 0;
    A->limit_hit = 0;
}

void *ec_mem_realloc(ec_Alloc *A, void *p, size_t old_n, size_t new_n) {
    size_t old = p ? old_n : 0;
    void *q;

    if (new_n == 0) {
        if (p) {
            A->func(A->ud, p, old, 0);
            A->used -= old;
        }
        return NULL;
    }

    if (new_n > old) {
        size_t total;
        if (ec_ckd_add_size(&total, A->used, new_n - old) || (A->limit && total > A->limit)) {
            A->limit_hit = 1;
            return NULL;
        }
    }

    q = A->func(A->ud, p, old, new_n);
    if (!q) return NULL;

    A->used = A->used - old + new_n;
    if (A->used > A->peak) A->peak = A->used;
    return q;
}

void *ec_mem_alloc(ec_Alloc *A, size_t n) {
    return ec_mem_realloc(A, NULL, 0, n);
}

void ec_mem_free(ec_Alloc *A, void *p, size_t n) {
    ec_mem_realloc(A, p, n, 0);
}

void *ec_mem_alloc_array(ec_Alloc *A, size_t count, size_t elem_size) {
    size_t n;
    if (ec_ckd_mul_size(&n, count, elem_size)) return NULL;
    return ec_mem_alloc(A, n);
}

void *ec_mem_realloc_array(ec_Alloc *A, void *p, size_t old_count, size_t new_count,
                           size_t elem_size) {
    size_t old_n, new_n;
    if (ec_ckd_mul_size(&new_n, new_count, elem_size)) return NULL;
    old_n = old_count * elem_size; /* was allocated, so cannot overflow */
    return ec_mem_realloc(A, p, old_n, new_n);
}

char *ec_mem_strndup(ec_Alloc *A, const char *s, size_t n) {
    size_t total;
    char *d;
    if (ec_ckd_add_size(&total, n, 1)) return NULL;
    d = (char *)ec_mem_alloc(A, total);
    if (!d) return NULL;
    if (n) memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

char *ec_mem_strdup(ec_Alloc *A, const char *s) {
    return ec_mem_strndup(A, s, strlen(s));
}

void ec_mem_free_str(ec_Alloc *A, char *s) {
    if (s) ec_mem_free(A, s, strlen(s) + 1);
}
