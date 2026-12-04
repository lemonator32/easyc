#include "host/host.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int ec_host_read_file(const char *path, char **data, size_t *len) {
    FILE *f;
    char *buf;
    size_t cap = 4096, n = 0;

    *data = NULL;
    *len = 0;

    f = fopen(path, "rb");
    if (!f) return -1;

    buf = (char *)malloc(cap);
    if (!buf) {
        fclose(f);
        errno = ENOMEM;
        return -1;
    }

    for (;;) {
        size_t got;
        if (cap - n < 2) { /* always keep room for the terminating NUL */
            char *nb;
            if (cap > SIZE_MAX / 2) {
                free(buf);
                fclose(f);
                errno = ENOMEM;
                return -1;
            }
            nb = (char *)realloc(buf, cap * 2);
            if (!nb) {
                free(buf);
                fclose(f);
                errno = ENOMEM;
                return -1;
            }
            buf = nb;
            cap *= 2;
        }
        got = fread(buf + n, 1, cap - n - 1, f);
        n += got;
        if (got == 0) break;
    }

    if (ferror(f)) {
        int e = errno ? errno : EIO;
        free(buf);
        fclose(f);
        errno = e;
        return -1;
    }

    fclose(f);
    buf[n] = '\0';
    *data = buf;
    *len = n;
    return 0;
}
