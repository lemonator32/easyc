/*
 * smoke_main.c - deterministic driver for the fuzz target, run by CTest on
 * every platform. For each file given on the command line it runs the whole
 * file, a set of prefixes (unterminated input), and pseudo-random byte
 * mutations.
 */
#include "host/host.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static uint32_t rng_state = 0x12345678u;

static uint32_t rng(void) { /* xorshift32 */
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static const char *const interesting[] = {
    "{", "}", "(", ")", "[", "]", ";", ",", "::", "<", ">", ">>", "?", "\"", "'",
    "/*", "*/", "//", "\\", "\n", "fn", "let", "if", "\xC3", "\xFF", "!", "0x", "1e",
};

static void mutate(uint8_t *buf, size_t *len, size_t cap) {
    int edits = 1 + (int)(rng() % 4), e;
    for (e = 0; e < edits; e++) {
        size_t pos = *len ? rng() % *len : 0;
        switch (rng() % 3) {
        case 0: /* overwrite a byte */
            if (*len) buf[pos] = (uint8_t)rng();
            break;
        case 1: /* delete a run */
            if (*len) {
                size_t n = 1 + rng() % 8;
                if (n > *len - pos) n = *len - pos;
                memmove(buf + pos, buf + pos + n, *len - pos - n);
                *len -= n;
            }
            break;
        default: { /* insert a token-ish fragment */
            const char *s = interesting[rng() % (sizeof interesting / sizeof interesting[0])];
            size_t n = strlen(s);
            if (*len + n > cap) break;
            memmove(buf + pos + n, buf + pos, *len - pos);
            memcpy(buf + pos, s, n);
            *len += n;
            break;
        }
        }
    }
}

int main(int argc, char **argv) {
    int i, runs = 0;
    for (i = 1; i < argc; i++) {
        char *src;
        size_t len, cut, cap;
        uint8_t *buf;
        int k;

        if (ec_host_read_file(argv[i], &src, &len) != 0) {
            perror(argv[i]);
            return 2;
        }
        LLVMFuzzerTestOneInput((const uint8_t *)src, len);
        runs++;

        /* prefixes: up to ~64 evenly spaced cut points */
        for (cut = 0; cut < len; cut += len / 64 + 1) {
            LLVMFuzzerTestOneInput((const uint8_t *)src, cut);
            runs++;
        }

        cap = len + 256;
        buf = (uint8_t *)malloc(cap);
        if (!buf) return 2;
        for (k = 0; k < 200; k++) {
            size_t n = len;
            memcpy(buf, src, len);
            mutate(buf, &n, cap);
            LLVMFuzzerTestOneInput(buf, n);
            runs++;
        }
        free(buf);
        free(src);
    }

    /* pathological nesting must be rejected, not overflow the C stack */
    {
        static char deep[64 * 1024];
        static const char *const pre[] = {"fn f() { let x = ", "fn f() ", "let *", "fn f() { if (x) "};
        static const char opener[] = {'(', '{', '*', '{'};
        size_t p;
        for (p = 0; p < sizeof pre / sizeof pre[0]; p++) {
            size_t n = strlen(pre[p]), j;
            memcpy(deep, pre[p], n);
            for (j = n; j < sizeof deep; j++) deep[j] = opener[p];
            LLVMFuzzerTestOneInput((const uint8_t *)deep, sizeof deep);
            runs++;
        }
    }

    printf("fuzz smoke: %d inputs, no failures\n", runs);
    return 0;
}
