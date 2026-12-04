#include "term.h"

#include <io.h>
#include <stdio.h>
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

int ec_term_stdin_tty(void) {
    return _isatty(_fileno(stdin));
}

static ec_State *volatile int_state;
static volatile LONG int_running, int_seen;

static BOOL WINAPI on_ctrl(DWORD type) {
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) return FALSE;
    if (int_running && int_state) ec_interrupt(int_state);
    else int_seen = 1;
    return TRUE;
}

void ec_term_catch_interrupt(ec_State *S) {
    int_state = S;
    SetConsoleCtrlHandler(on_ctrl, TRUE);
}

void ec_term_set_running(int on) {
    int_running = on;
}

int ec_term_take_sigint(void) {
    LONG seen = int_seen;
    int_seen = 0;
    return seen != 0;
}

double ec_term_now_ms(void) {
    LARGE_INTEGER freq, now;
    if (!QueryPerformanceFrequency(&freq) || !QueryPerformanceCounter(&now)) return 0;
    return (double)now.QuadPart * 1000.0 / (double)freq.QuadPart;
}
