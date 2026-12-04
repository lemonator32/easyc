/*
 * intern.h - string interning. Interned strings compare equal by pointer.
 */
#ifndef EC_FRONT_INTERN_H
#define EC_FRONT_INTERN_H

#include "core/arena.h"

#include <stddef.h>
#include <stdint.h>

typedef struct ec_Interns {
    ec_Arena    *arena;
    const char **slots;
    size_t       cap, count;
} ec_Interns;

void        ec_interns_init(ec_Interns *I, ec_Arena *arena);
void        ec_interns_free(ec_Interns *I);
const char *ec_intern(ec_Interns *I, const char *s, size_t len); /* NULL on OOM */

uint32_t ec_hash_bytes(const char *s, size_t n);

#endif /* EC_FRONT_INTERN_H */
