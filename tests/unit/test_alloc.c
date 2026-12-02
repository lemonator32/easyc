#include "core/alloc.h"
#include "ectest.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct Backend {
    size_t live;
    size_t calls;
    int    fail_next;
} Backend;

static void *backend_alloc(void *ud, void *p, size_t old_size, size_t new_size) {
    Backend *b = (Backend *)ud;
    void *q;
    b->calls++;
    if (new_size == 0) {
        free(p);
        b->live -= old_size;
        return NULL;
    }
    if (b->fail_next) {
        b->fail_next = 0;
        return NULL;
    }
    q = realloc(p, new_size);
    if (q) b->live = b->live - old_size + new_size;
    return q;
}

EC_TEST(alloc_tracks_usage) {
    Backend be = {0, 0, 0};
    ec_Alloc A;
    char *p;

    ec_alloc_init(&A, backend_alloc, &be, 0);
    p = (char *)ec_mem_alloc(&A, 100);
    EC_CHECK(p != NULL);
    EC_CHECK_EQ_U(A.used, 100);
    memset(p, 'x', 100);

    p = (char *)ec_mem_realloc(&A, p, 100, 300);
    EC_CHECK(p != NULL);
    EC_CHECK_EQ_U(A.used, 300);
    EC_CHECK_EQ_U(A.peak, 300);
    EC_CHECK(p[99] == 'x');

    p = (char *)ec_mem_realloc(&A, p, 300, 50);
    EC_CHECK(p != NULL);
    EC_CHECK_EQ_U(A.used, 50);
    EC_CHECK_EQ_U(A.peak, 300);

    ec_mem_free(&A, p, 50);
    EC_CHECK_EQ_U(A.used, 0);
    EC_CHECK_EQ_U(be.live, 0);
}

EC_TEST(alloc_enforces_limit) {
    Backend be = {0, 0, 0};
    ec_Alloc A;
    char *p, *q;

    ec_alloc_init(&A, backend_alloc, &be, 128);
    p = (char *)ec_mem_alloc(&A, 100);
    EC_CHECK(p != NULL);
    EC_CHECK(!A.limit_hit);

    q = (char *)ec_mem_alloc(&A, 64);
    EC_CHECK(q == NULL);
    EC_CHECK(A.limit_hit);
    EC_CHECK_EQ_U(A.used, 100);

    p[0] = 'a';
    q = (char *)ec_mem_realloc(&A, p, 100, 128); /* exactly at the limit */
    EC_CHECK(q != NULL);
    if (q) p = q;
    EC_CHECK_EQ_U(A.used, 128);

    q = (char *)ec_mem_realloc(&A, p, 128, 129); /* one over: p stays valid */
    EC_CHECK(q == NULL);
    EC_CHECK_EQ_U(A.used, 128);
    EC_CHECK(p[0] == 'a');

    ec_mem_free(&A, p, 128);
    EC_CHECK_EQ_U(A.used, 0);
    EC_CHECK_EQ_U(be.live, 0);
}

EC_TEST(alloc_array_overflow_is_refused) {
    Backend be = {0, 0, 0};
    ec_Alloc A;
    void *p;

    ec_alloc_init(&A, backend_alloc, &be, 0);
    p = ec_mem_alloc_array(&A, SIZE_MAX / 2 + 1, 2);
    EC_CHECK(p == NULL);
    EC_CHECK_EQ_U(be.calls, 0); /* rejected before reaching the backend */

    p = ec_mem_alloc_array(&A, 4, sizeof(int));
    EC_CHECK(p != NULL);
    p = ec_mem_realloc_array(&A, p, 4, 8, sizeof(int));
    EC_CHECK(p != NULL);
    EC_CHECK_EQ_U(A.used, 8 * sizeof(int));
    ec_mem_free(&A, p, 8 * sizeof(int));
    EC_CHECK_EQ_U(be.live, 0);
}

EC_TEST(alloc_backend_failure) {
    Backend be = {0, 0, 1};
    ec_Alloc A;
    void *p;

    ec_alloc_init(&A, backend_alloc, &be, 0);
    p = ec_mem_alloc(&A, 32);
    EC_CHECK(p == NULL);
    EC_CHECK(!A.limit_hit); /* out of memory, not over the limit */
    EC_CHECK_EQ_U(A.used, 0);
}

EC_TEST(alloc_zero_and_null) {
    ec_Alloc A;
    ec_alloc_init(&A, NULL, NULL, 0); /* default libc backend */
    EC_CHECK(ec_mem_alloc(&A, 0) == NULL);
    ec_mem_free(&A, NULL, 0);
    EC_CHECK_EQ_U(A.used, 0);
}

EC_TEST(alloc_strdup) {
    ec_Alloc A;
    char *s, *n;

    ec_alloc_init(&A, NULL, NULL, 0);
    s = ec_mem_strdup(&A, "hello");
    EC_CHECK_STR(s, "hello");
    EC_CHECK_EQ_U(A.used, 6);
    n = ec_mem_strndup(&A, "hello", 3);
    EC_CHECK_STR(n, "hel");
    ec_mem_free_str(&A, s);
    ec_mem_free_str(&A, n);
    EC_CHECK_EQ_U(A.used, 0);
}
