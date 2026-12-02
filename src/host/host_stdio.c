#include "host/host.h"

#include <stdio.h>

void ec_host_write_stdout(void *ud, const char *data, size_t len) {
    (void)ud;
    fwrite(data, 1, len, stdout);
}

void ec_host_write_stderr(void *ud, const char *data, size_t len) {
    (void)ud;
    fwrite(data, 1, len, stderr);
}
