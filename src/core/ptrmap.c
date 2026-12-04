#include "core/ptrmap.h"

#include <stdint.h>
#include <string.h>

static size_t hash_ptr(const void *p) {
    uint64_t x = (uint64_t)(uintptr_t)p;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    return (size_t)x;
}

void ec_ptrmap_init(ec_PtrMap *M, ec_Alloc *A) {
    M->A = A;
    M->keys = NULL;
    M->vals = NULL;
    M->cap = M->count = 0;
}

void ec_ptrmap_free(ec_PtrMap *M) {
    ec_mem_free(M->A, (void *)M->keys, M->cap * sizeof *M->keys);
    ec_mem_free(M->A, M->vals, M->cap * sizeof *M->vals);
    M->keys = NULL;
    M->vals = NULL;
    M->cap = M->count = 0;
}

void *ec_ptrmap_get(const ec_PtrMap *M, const void *key) {
    size_t i;
    if (!M->cap) return NULL;
    i = hash_ptr(key) & (M->cap - 1);
    while (M->keys[i]) {
        if (M->keys[i] == key) return M->vals[i];
        i = (i + 1) & (M->cap - 1);
    }
    return NULL;
}

static int grow(ec_PtrMap *M) {
    size_t ncap = M->cap ? M->cap * 2 : 64, i;
    const void **nk = (const void **)ec_mem_alloc_array(M->A, ncap, sizeof *nk);
    void **nv = (void **)ec_mem_alloc_array(M->A, ncap, sizeof *nv);
    if (!nk || !nv) {
        ec_mem_free(M->A, (void *)nk, nk ? ncap * sizeof *nk : 0);
        ec_mem_free(M->A, nv, nv ? ncap * sizeof *nv : 0);
        return -1;
    }
    memset((void *)nk, 0, ncap * sizeof *nk);
    memset(nv, 0, ncap * sizeof *nv);
    for (i = 0; i < M->cap; i++) {
        if (M->keys[i]) {
            size_t j = hash_ptr(M->keys[i]) & (ncap - 1);
            while (nk[j]) j = (j + 1) & (ncap - 1);
            nk[j] = M->keys[i];
            nv[j] = M->vals[i];
        }
    }
    ec_ptrmap_free(M);
    M->keys = nk;
    M->vals = nv;
    M->cap = ncap;
    return 0;
}

int ec_ptrmap_put(ec_PtrMap *M, const void *key, void *val) {
    size_t i, count = M->count;
    if ((count + 1) * 2 > M->cap) {
        if (grow(M) != 0) return -1;
        M->count = count; /* ec_ptrmap_free reset it */
    }
    i = hash_ptr(key) & (M->cap - 1);
    while (M->keys[i]) {
        if (M->keys[i] == key) {
            M->vals[i] = val;
            return 0;
        }
        i = (i + 1) & (M->cap - 1);
    }
    M->keys[i] = key;
    M->vals[i] = val;
    M->count++;
    return 0;
}
