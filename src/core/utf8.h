/*
 * utf8.h - strict UTF-8 decoding and encoding.
 */
#ifndef EC_CORE_UTF8_H
#define EC_CORE_UTF8_H

#include <stddef.h>
#include <stdint.h>

static inline int ec_utf8_is_cont(unsigned char c) {
    return (c & 0xC0u) == 0x80u;
}

/* Decode one code point from s[0..n). Returns its length in bytes (1-4), or
 * 0 if the bytes are not valid UTF-8 (truncated, overlong, surrogate, or
 * above U+10FFFF). */
static inline int ec_utf8_decode(const unsigned char *s, size_t n, uint32_t *cp) {
    uint32_t c, v;
    if (n == 0) return 0;
    c = s[0];
    if (c < 0x80u) {
        *cp = c;
        return 1;
    }
    if (c >= 0xC2u && c <= 0xDFu) {
        if (n < 2 || !ec_utf8_is_cont(s[1])) return 0;
        *cp = ((c & 0x1Fu) << 6) | (uint32_t)(s[1] & 0x3Fu);
        return 2;
    }
    if (c >= 0xE0u && c <= 0xEFu) {
        if (n < 3 || !ec_utf8_is_cont(s[1]) || !ec_utf8_is_cont(s[2])) return 0;
        v = ((c & 0x0Fu) << 12) | ((uint32_t)(s[1] & 0x3Fu) << 6) | (uint32_t)(s[2] & 0x3Fu);
        if (v < 0x800u || (v >= 0xD800u && v <= 0xDFFFu)) return 0;
        *cp = v;
        return 3;
    }
    if (c >= 0xF0u && c <= 0xF4u) {
        if (n < 4 || !ec_utf8_is_cont(s[1]) || !ec_utf8_is_cont(s[2]) || !ec_utf8_is_cont(s[3]))
            return 0;
        v = ((c & 0x07u) << 18) | ((uint32_t)(s[1] & 0x3Fu) << 12) |
            ((uint32_t)(s[2] & 0x3Fu) << 6) | (uint32_t)(s[3] & 0x3Fu);
        if (v < 0x10000u || v > 0x10FFFFu) return 0;
        *cp = v;
        return 4;
    }
    return 0;
}

/* Encode a valid code point into out (at least 4 bytes). Returns the length. */
static inline int ec_utf8_encode(uint32_t cp, char *out) {
    if (cp < 0x80u) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

#endif /* EC_CORE_UTF8_H */
