#define _POSIX_C_SOURCE 200809L

#include "term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* WASI has no signals: Ctrl-C is left to the runtime (wasmtime ends the
 * process), and the interrupt hooks do nothing. */
#if !defined(__wasi__)
#  include <signal.h>
#endif

int ec_term_stderr_color(void) {
    const char *no_color = getenv("NO_COLOR");
    const char *term = getenv("TERM");
    if (no_color && *no_color) return 0;
    if (term && strcmp(term, "dumb") == 0) return 0;
    return isatty(fileno(stderr));
}

int ec_term_stdin_tty(void) {
    return isatty(fileno(stdin));
}

double ec_term_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

#if !defined(__wasi__)

static ec_State *volatile int_state;
static volatile sig_atomic_t int_running, int_seen;

static void on_sigint(int sig) {
    (void)sig;
    if (int_running && int_state) ec_interrupt(int_state);
    else int_seen = 1;
}

void ec_term_catch_interrupt(ec_State *S) {
    struct sigaction sa;
    int_state = S;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* no SA_RESTART: a pending read returns */
    sigaction(SIGINT, &sa, NULL);
}

void ec_term_set_running(int on) {
    int_running = on;
}

int ec_term_take_sigint(void) {
    int seen = int_seen;
    int_seen = 0;
    return seen;
}

#else /* __wasi__ */

void ec_term_catch_interrupt(ec_State *S) {
    (void)S;
}

void ec_term_set_running(int on) {
    (void)on;
}

int ec_term_take_sigint(void) {
    return 0;
}

#endif
