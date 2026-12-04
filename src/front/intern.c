#include "front/intern.h"

#include <string.h>

uint32_t ec_hash_bytes(const char *s, size_t n) {
    uint32_t h = 2166136261u; /* FNV-1a */
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= (unsigned char)s[i];
        h *= 16777619u;
    }
    return h;
}

void ec_interns_init(ec_Interns *I, ec_Arena *arena) {
    I->arena = arena;
    I->slots = NULL;
    I->cap = 0;
    I->count = 0;
}

void ec_interns_free(ec_Interns *I) {
    ec_mem_free(I->arena->A, (void *)I->slots, I->cap * sizeof *I->slots);
    I->slots = NULL;
    I->cap = I->count = 0;
}

static int grow(ec_Interns *I) {
    size_t ncap = I->cap ? I->cap * 2 : 256, i;
    const char **ns = (const char **)ec_mem_alloc_array(I->arena->A, ncap, sizeof *ns);
    if (!ns) return -1;
    memset((void *)ns, 0, ncap * sizeof *ns);
    for (i = 0; i < I->cap; i++) {
        const char *s = I->slots[i];
        if (s) {
            size_t j = ec_hash_bytes(s, strlen(s)) & (ncap - 1);
            while (ns[j]) j = (j + 1) & (ncap - 1);
            ns[j] = s;
        }
    }
    ec_mem_free(I->arena->A, (void *)I->slots, I->cap * sizeof *I->slots);
    I->slots = ns;
    I->cap = ncap;
    return 0;
}

const char *ec_intern(ec_Interns *I, const char *s, size_t len) {
    size_t j;
    char *copy;
    if ((I->count + 1) * 2 > I->cap && grow(I) != 0) {
        I->arena->oom = 1;
        return NULL;
    }
    j = ec_hash_bytes(s, len) & (I->cap - 1);
    while (I->slots[j]) {
        const char *e = I->slots[j];
        if (strncmp(e, s, len) == 0 && e[len] == '\0') return e;
        j = (j + 1) & (I->cap - 1);
    }
    copy = ec_arena_strndup(I->arena, s, len);
    if (!copy) return NULL;
    I->slots[j] = copy;
    I->count++;
    return copy;
}
