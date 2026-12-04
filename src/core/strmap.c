#include "core/strmap.h"

#include <string.h>

static uint32_t hash_bytes(const char *s, size_t n) {
    uint32_t h = 2166136261u; /* FNV-1a */
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= (unsigned char)s[i];
        h *= 16777619u;
    }
    return h;
}

void ec_strmap_init(ec_StrMap *m, ec_Alloc *A) {
    m->A = A;
    m->items = NULL;
    m->cap = 0;
    m->count = 0;
}

void ec_strmap_free(ec_StrMap *m) {
    ec_mem_free(m->A, m->items, m->cap * sizeof *m->items);
    m->items = NULL;
    m->cap = 0;
    m->count = 0;
}

static ec_StrMapEntry *find_slot(ec_StrMapEntry *items, size_t cap, const char *key, size_t len,
                                 uint32_t h) {
    size_t mask = cap - 1, i;
    for (i = (size_t)h & mask;; i = (i + 1) & mask) {
        ec_StrMapEntry *e = &items[i];
        if (!e->key) return e;
        if (e->hash == h && e->len == len && memcmp(e->key, key, len) == 0) return e;
    }
}

void *ec_strmap_get(const ec_StrMap *m, const char *key, size_t len) {
    ec_StrMapEntry *e;
    if (!m->cap) return NULL;
    e = find_slot(m->items, m->cap, key, len, hash_bytes(key, len));
    return e->key ? e->value : NULL;
}

static int grow(ec_StrMap *m) {
    size_t ncap = m->cap ? m->cap * 2 : 16, i;
    ec_StrMapEntry *items;
    if (ncap < m->cap) return -1;
    items = (ec_StrMapEntry *)ec_mem_alloc_array(m->A, ncap, sizeof *items);
    if (!items) return -1;
    memset(items, 0, ncap * sizeof *items);
    for (i = 0; i < m->cap; i++) {
        const ec_StrMapEntry *old = &m->items[i];
        if (old->key) *find_slot(items, ncap, old->key, old->len, old->hash) = *old;
    }
    ec_mem_free(m->A, m->items, m->cap * sizeof *m->items);
    m->items = items;
    m->cap = ncap;
    return 0;
}

int ec_strmap_add(ec_StrMap *m, const char *key, size_t len, void *value) {
    uint32_t h = hash_bytes(key, len);
    ec_StrMapEntry *e;
    if ((m->count + 1) * 4 > m->cap * 3 && grow(m) != 0) return -1;
    e = find_slot(m->items, m->cap, key, len, h);
    if (e->key) return 1;
    e->key = key;
    e->len = len;
    e->hash = h;
    e->value = value;
    m->count++;
    return 0;
}
