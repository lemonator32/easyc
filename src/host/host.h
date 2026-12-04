/*
 * host.h - optional desktop host helpers (file loading, stdio sinks).
 *
 * These live outside the library core, which never touches the OS. The CLI
 * and test runner link them; sandboxed and WASM embedders can leave them out.
 */
#ifndef EC_HOST_HOST_H
#define EC_HOST_HOST_H

#include <stddef.h>

/* Read a whole file into a malloc'd, NUL-terminated buffer. Returns 0 on
 * success; -1 with errno set on failure. Free *data with free(). */
int ec_host_read_file(const char *path, char **data, size_t *len);

/* ec_WriteFn-compatible sinks. ud is ignored. */
void ec_host_write_stdout(void *ud, const char *data, size_t len);
void ec_host_write_stderr(void *ud, const char *data, size_t len);

#endif /* EC_HOST_HOST_H */
