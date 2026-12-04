/*
 * map.c - maps (`V name[K]`, docs/DEFERRED_FEATURES.md).
 *
 * See ec_Map in vm/object.h for the representation.
 */
#include "api/state.h"
#include "vm/module.h"
#include "vm/object.h"

#include <string.h>

/* ---- SipHash-1-3 ------------------------------------------------------------------ */

#define ROTL(x, b) (uint64_t)(((x) << (b)) | ((x) >> (64 - (b))))

#define SIPROUND                                                                            \
    do {                                                                                    \
        v0 += v1;                                                                           \
        v1 = ROTL(v1, 13);                                                                  \
        v1 ^= v0;                                                                           \
        v0 = ROTL(v0, 32);                                                                  \
        v2 += v3;                                                                           \
        v3 = ROTL(v3, 16);                                                                  \
        v3 ^= v2;                                                                           \
        v0 += v3;                                                                           \
        v3 = ROTL(v3, 21);                                                                  \
        v3 ^= v0;                                                                           \
        v2 += v1;                                                                           \
        v1 = ROTL(v1, 17);                                                                  \
        v1 ^= v2;                                                                           \
        v2 = ROTL(v2, 32);                                                                  \
    } while (0)

static uint64_t read_le64(const unsigned char *p) {
    uint64_t v;
    memcpy(&v, p, 8);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    v = __builtin_bswap64(v);
#endif
    return v;
}

#define SIP_INIT(key)                                                                       \
    uint64_t v0 = 0x736f6d6570736575ull ^ (key)[0];                                         \
    uint64_t v1 = 0x646f72616e646f6dull ^ (key)[1];                                         \
    uint64_t v2 = 0x6c7967656e657261ull ^ (key)[0];                                         \
    uint64_t v3 = 0x7465646279746573ull ^ (key)[1]

/* The last block (holding the length) and the finalization. */
#define SIP_FINISH(b)                                                                       \
    do {                                                                                    \
        v3 ^= (b);                                                                          \
        SIPROUND;                                                                           \
        v0 ^= (b);                                                                          \
        v2 ^= 0xff;                                                                         \
        SIPROUND;                                                                           \
        SIPROUND;                                                                           \
        SIPROUND;                                                                           \
    } while (0)

static uint64_t siphash13(const uint64_t key[2], const void *data, size_t len) {
    const unsigned char *p = (const unsigned char *)data;
    uint64_t b = (uint64_t)len << 56, m;
    size_t i, tail = len & 7;
    SIP_INIT(key);
    for (i = 0; i + 8 <= len; i += 8) {
        m = read_le64(p + i);
        v3 ^= m;
        SIPROUND;
        v0 ^= m;
    }
    m = 0;
    while (tail--) m |= (uint64_t)p[i + tail] << (8 * tail);
    b |= m;
    SIP_FINISH(b);
    return v0 ^ v1 ^ v2 ^ v3;
}

/* siphash13 of the 8 little-endian bytes of x, without going through memory. */
static uint64_t siphash13_u64(const uint64_t key[2], uint64_t x) {
    SIP_INIT(key);
    v3 ^= x;
    SIPROUND;
    v0 ^= x;
    SIP_FINISH((uint64_t)8 << 56);
    return v0 ^ v1 ^ v2 ^ v3;
}

/* 31 bits: the top bit of ec_Map.hashes marks removed entries. */
static uint32_t key_hash(const ec_State *S, const ec_Map *m, ec_Value key) {
    uint64_t h;
    if (m->info->strkey) {
        /* Strings are immutable, so the hash is computed once. The top bit
         * marks it as computed; the map's own hashes use 31 bits. */
        ec_String *s = (ec_String *)key.ref;
        if (s && s->hash) return s->hash & ~EC_MAP_REMOVED;
        h = siphash13(S->hash_key, ec_str_data(s), ec_str_len(s));
        h = (uint32_t)(h ^ (h >> 32)) & ~EC_MAP_REMOVED;
        if (s) s->hash = (uint32_t)h | EC_MAP_REMOVED;
        return (uint32_t)h;
    } else {
        h = siphash13_u64(S->hash_key, key.u);
    }
    return (uint32_t)(h ^ (h >> 32)) & ~EC_MAP_REMOVED;
}

static int key_eq(const ec_Map *m, ec_Value a, ec_Value b) {
    if (m->info->strkey) return ec_str_eq((const ec_String *)a.ref, (const ec_String *)b.ref);
    return a.u == b.u;
}

static ec_Value *entry(const ec_Map *m, uint32_t e) {
    return m->ents->data + (size_t)e * m->ents->esz;
}

/* ---- tables ----------------------------------------------------------------------- */

static void *grow(ec_State *S, void *p, size_t old_bytes, size_t new_bytes) {
    void *np = ec_mem_realloc(&S->alloc, p, old_bytes, new_bytes);
    if (np) ec_gc_account(S, (long long)new_bytes - (long long)old_bytes);
    return np;
}

static void free_tables(ec_State *S, ec_Map *m) {
    ec_mem_free(&S->alloc, m->hashes, (size_t)m->hcap * sizeof *m->hashes);
    ec_mem_free(&S->alloc, m->index, (size_t)m->icap * sizeof *m->index);
    ec_gc_account(S, -(long long)(((size_t)m->hcap + m->icap) * sizeof(uint32_t)));
    m->hashes = m->index = NULL;
    m->hcap = m->icap = 0;
}

/* Rebuild the index for the current entries with icap slots. */
static int rebuild_index(ec_State *S, ec_Map *m, uint32_t icap) {
    uint32_t *ix, e;
    size_t bytes = (size_t)icap * sizeof *ix;
    if (icap != m->icap) {
        ix = (uint32_t *)ec_mem_alloc(&S->alloc, bytes);
        if (!ix) return -1;
        ec_mem_free(&S->alloc, m->index, (size_t)m->icap * sizeof *m->index);
        ec_gc_account(S, (long long)bytes - (long long)((size_t)m->icap * sizeof *ix));
        m->index = ix;
        m->icap = icap;
    }
    memset(m->index, 0, bytes);
    for (e = 0; e < m->ents->len; e++) {
        uint32_t i;
        if (m->hashes[e] & EC_MAP_REMOVED) continue;
        for (i = m->hashes[e] & (icap - 1); m->index[i]; i = (i + 1) & (icap - 1)) {
        }
        m->index[i] = e + 1;
    }
    return 0;
}

/* Size the hashes and the index for the entries' capacity. */
static int fit_tables(ec_State *S, ec_Map *m) {
    uint32_t ncap = m->ents->cap, icap;
    if (ncap > 0x40000000u) return -2;
    if (ncap > m->hcap) {
        size_t ob = (size_t)m->hcap * sizeof *m->hashes, nb = (size_t)ncap * sizeof *m->hashes;
        uint32_t *nh = (uint32_t *)grow(S, m->hashes, ob, nb);
        if (!nh) return -1;
        m->hashes = nh;
        m->hcap = ncap;
    }
    icap = 8;
    while (icap < ncap * 2) icap *= 2;
    if (icap > m->icap) return rebuild_index(S, m, icap);
    return 0;
}

/* Make room for one more entry: compact if half the entries are removed,
 * else grow. Returns 0, -1 on out of memory, -2 if too large. Nothing
 * visible changes when it fails, so the instruction can be retried. */
static int make_room(ec_State *S, ec_Map *m) {
    ec_Dyn *d = m->ents;
    if (d->len < d->cap) return fit_tables(S, m);
    if (d->len > 0 && (d->len - m->count) * 2 >= d->len) {
        /* Compact into a new entries object, keeping the order. */
        int too_big;
        uint32_t e, n = 0;
        ec_Dyn *nd = ec_dyn_new_len(S, d->esz, m->elay, d->cap, &too_big);
        if (!nd) return too_big ? -2 : -1;
        for (e = 0; e < d->len; e++) {
            if (m->hashes[e] & EC_MAP_REMOVED) continue;
            memcpy(nd->data + (size_t)n * d->esz, entry(m, e), d->esz * sizeof(ec_Value));
            m->hashes[n++] = m->hashes[e];
        }
        nd->len = n;
        d->len = 0;
        d->obj.chunk = EC_CHUNK_MOVED;
        m->ents = nd;
        /* The index must not refer to the old numbering, even if this fails. */
        memset(m->index, 0, (size_t)m->icap * sizeof *m->index);
        return rebuild_index(S, m, m->icap);
    }
    {
        int rc = ec_dyn_reserve(S, d, 1);
        if (rc) return rc;
    }
    return fit_tables(S, m);
}

/* ---- operations ------------------------------------------------------------------- */

ec_Map *ec_map_new(ec_State *S, const struct ec_MapInfo *info, const ec_Layout *elay) {
    ec_Map *m = (ec_Map *)ec_mem_alloc(&S->alloc, sizeof *m);
    ec_Dyn *d;
    if (!m) return NULL;
    memset(m, 0, sizeof *m);
    m->info = info;
    m->elay = elay;
    if (ec_gc_track(S, &m->obj, OBJ_MAP) != 0) {
        ec_mem_free(&S->alloc, m, sizeof *m);
        return NULL;
    }
    ec_gc_account(S, (long long)sizeof *m);
    /* The map is reachable from nowhere yet, but collections only happen
     * between instructions, so creating its entries cannot free it. */
    d = ec_dyn_new(S, elay->nslots, elay);
    if (!d) return NULL;
    m->ents = d;
    return m;
}

/* An index slot whose entry was removed. Lookups probe past it; it is
 * dropped when the index is rebuilt. Removed entries are never reached
 * through the index, so integer keys need not check the entry's hash. */
#define TOMBSTONE UINT32_MAX

/* The entry number of `key` (hash h), or -1; *slot gets its index slot. */
static int64_t lookup(const ec_Map *m, ec_Value key, uint32_t h, uint32_t *slot) {
    uint32_t i, mask = m->icap - 1;
    if (!m->icap) return -1;
    for (i = h & mask; m->index[i]; i = (i + 1) & mask) {
        uint32_t e;
        if (m->index[i] == TOMBSTONE) continue;
        e = m->index[i] - 1;
        if (m->info->strkey ? m->hashes[e] == h && key_eq(m, entry(m, e)[0], key)
                            : entry(m, e)[0].u == key.u) {
            *slot = i;
            return e;
        }
    }
    return -1;
}

int64_t ec_map_find(ec_State *S, const ec_Map *m, ec_Value key) {
    uint32_t slot;
    if (!m->icap) return -1;
    return lookup(m, key, key_hash(S, m, key), &slot);
}

int64_t ec_map_put(ec_State *S, ec_Map *m, ec_Value key, int *added) {
    uint32_t h = key_hash(S, m, key), i, e, mask;
    int64_t found = lookup(m, key, h, &i);
    int rc;
    *added = 0;
    if (found >= 0) return found;
    rc = make_room(S, m);
    if (rc) return rc;
    mask = m->icap - 1;
    for (i = h & mask; m->index[i]; i = (i + 1) & mask) {
    }
    e = m->ents->len++;
    memset(entry(m, e), 0, m->ents->esz * sizeof(ec_Value));
    entry(m, e)[0] = key;
    m->hashes[e] = h;
    m->index[i] = e + 1;
    m->count++;
    m->version++;
    *added = 1;
    return e;
}

int ec_map_remove(ec_State *S, ec_Map *m, ec_Value key) {
    uint32_t slot;
    int64_t e;
    if (!m->icap) return 0;
    e = lookup(m, key, key_hash(S, m, key), &slot);
    if (e < 0) return 0;
    /* The entry stays, flagged, until the entries are compacted, so the
     * others keep their numbers. Zeroing it lets the collector free what it
     * held. */
    m->index[slot] = TOMBSTONE;
    m->hashes[e] |= EC_MAP_REMOVED;
    memset(entry(m, (uint32_t)e), 0, m->ents->esz * sizeof(ec_Value));
    m->count--;
    m->version++;
    return 1;
}

int ec_map_clear(ec_State *S, ec_Map *m) {
    ec_Dyn *nd;
    if (m->ents->len == 0) return 0;
    nd = ec_dyn_new(S, m->ents->esz, m->elay);
    if (!nd) return -1;
    m->ents->len = 0;
    m->ents->obj.chunk = EC_CHUNK_MOVED;
    m->ents = nd;
    free_tables(S, m);
    m->count = 0;
    m->version++;
    return 0;
}

/* Called by ec_obj_free (vm/object.c): the entries are an object of their own. */
size_t ec_map_free_tables(ec_State *S, ec_Map *m);
size_t ec_map_free_tables(ec_State *S, ec_Map *m) {
    size_t bytes = ((size_t)m->hcap + m->icap) * sizeof(uint32_t);
    ec_mem_free(&S->alloc, m->hashes, (size_t)m->hcap * sizeof *m->hashes);
    ec_mem_free(&S->alloc, m->index, (size_t)m->icap * sizeof *m->index);
    return bytes;
}
