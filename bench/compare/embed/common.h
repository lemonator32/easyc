/*
 * common.h - helpers shared by the embedding comparison hosts.
 *
 * Not part of the comparison: the line counts in run.py leave this file out.
 * read_file is needed by the hosts whose library has no C function to load a
 * script file (EasyC without its optional host helpers, Wren and Janet); the
 * Lua host uses luaL_dofile instead.
 */
#ifndef COMPARE_COMMON_H
#define COMPARE_COMMON_H

#define _POSIX_C_SOURCE 199309L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* Number of calls in each timing loop. */
#define CALLS 1000000

static inline uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

/* The whole file, NUL-terminated, in a malloc'd buffer; NULL on failure. */
static inline char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    char *buf = NULL;
    long n;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) >= 0 && fseek(f, 0, SEEK_SET) == 0 &&
        (buf = malloc((size_t)n + 1)) != NULL) {
        if (fread(buf, 1, (size_t)n, f) == (size_t)n) {
            buf[n] = '\0';
            *len = (size_t)n;
        } else {
            free(buf);
            buf = NULL;
        }
    }
    fclose(f);
    return buf;
}

/* Timings go to standard error, one "name value" per line, for run.py. */
static inline void report_times(uint64_t setup_ns, uint64_t to_script_ns, uint64_t to_c_ns) {
    fprintf(stderr, "setup_us %.1f\n", (double)setup_ns / 1e3);
    fprintf(stderr, "c_to_script_ns %.1f\n", (double)to_script_ns / CALLS);
    fprintf(stderr, "script_to_c_ns %.1f\n", (double)to_c_ns / CALLS);
}

#endif
