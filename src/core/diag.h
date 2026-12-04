/*
 * diag.h - diagnostic collection and rendering.
 */
#ifndef EC_CORE_DIAG_H
#define EC_CORE_DIAG_H

#include "core/alloc.h"
#include "easyc.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__) || defined(__clang__)
#  define EC_PRINTF_LIKE(fmt_idx, args_idx) __attribute__((format(printf, fmt_idx, args_idx)))
#else
#  define EC_PRINTF_LIKE(fmt_idx, args_idx)
#endif

typedef struct ec_DiagList {
    ec_Alloc      *A;
    ec_Diagnostic *items; /* file and message strings are owned by the list */
    size_t         count;
    size_t         cap;
    size_t         error_count;
} ec_DiagList;

void ec_diag_init(ec_DiagList *L, ec_Alloc *A);
void ec_diag_clear(ec_DiagList *L); /* drop all diagnostics, keep capacity */
void ec_diag_free(ec_DiagList *L);  /* release everything */

/* Append a diagnostic. Returns 0 on success, -1 if out of memory (the
 * diagnostic is dropped). */
int ec_diag_add(ec_DiagList *L, ec_Severity sev, const char *file, uint32_t line, uint32_t col,
                uint32_t end_line, uint32_t end_col, const char *fmt, ...) EC_PRINTF_LIKE(8, 9);
int ec_diag_addv(ec_DiagList *L, ec_Severity sev, const char *file, uint32_t line, uint32_t col,
                 uint32_t end_line, uint32_t end_col, const char *fmt, va_list ap);

/* Drop the diagnostics after the first `count`. */
void ec_diag_truncate(ec_DiagList *L, size_t count);

/* Implementation of the public ec_diagnostic_format(). */
size_t ec_diag_format(const ec_Diagnostic *d, const char *src, size_t src_len, unsigned flags,
                      char *buf, size_t buf_size);

#endif /* EC_CORE_DIAG_H */
