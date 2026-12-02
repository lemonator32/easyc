#include "term.h"

#include <stdlib.h>

#define WIN32_LEAN_AND_MEAN
#ifdef _MSC_VER
#  pragma warning(push, 0)
#endif
#include <windows.h>
#ifdef _MSC_VER
#  pragma warning(pop)
#endif

#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#  define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif

int ec_term_stderr_color(void) {
    const char *no_color = getenv("NO_COLOR");
    HANDLE h;
    DWORD mode = 0;

    if (no_color && *no_color) return 0;

    h = GetStdHandle(STD_ERROR_HANDLE);
    if (h == NULL || h == INVALID_HANDLE_VALUE) return 0;
    if (!GetConsoleMode(h, &mode)) return 0; /* redirected, or not a console */
    if (mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) return 1;
    return SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
}
