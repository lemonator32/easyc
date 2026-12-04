/*
 * fmt.h - parsed printf-style formats (print). The checker parses and
 * type-checks literal formats at load time; the VM only interprets pieces.
 */
#ifndef EC_CORE_FMT_H
#define EC_CORE_FMT_H

#include <stdint.h>

enum {
    EC_FMT_MINUS = 1, EC_FMT_PLUS = 2, EC_FMT_SPACE = 4, EC_FMT_ZERO = 8, EC_FMT_HASH = 16
};

typedef struct ec_FmtPiece {
    const char *text;   /* literal text (is_arg == 0) */
    uint32_t    len;
    uint8_t     is_arg;
    char        conv;   /* d i u x X o f F e E g G s c */
    uint8_t     flags;
    uint8_t     kind;   /* runtime value kind of the argument (set by the compiler) */
    int32_t     width;  /* -1 = none */
    int32_t     prec;   /* -1 = none */
} ec_FmtPiece;

typedef struct ec_Fmt {
    ec_FmtPiece *pieces;
    uint32_t     count;
    uint32_t     nargs;
} ec_Fmt;

#endif /* EC_CORE_FMT_H */
