#include "core/vec.h"

void *ec_vec_grow(ec_Alloc *A, void *items, size_t *cap, size_t need, size_t elem, int *err) {
    size_t ncap = *cap ? *cap : 8;
    void *p;
    while (ncap < need) {
        if (ncap > ((size_t)-1) / 2) {
            *err = 1;
            return items;
        }
        ncap *= 2;
    }
    p = ec_mem_realloc_array(A, items, *cap, ncap, elem);
    if (!p) {
        *err = 1;
        return items;
    }
    *cap = ncap;
    return p;
}
