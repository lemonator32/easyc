#ifndef EC_CLI_TERM_H
#define EC_CLI_TERM_H

#include "easyc.h"

/* Returns nonzero if diagnostics on stderr should be colored: stderr is a
 * terminal, NO_COLOR is unset, and (on Windows) VT processing could be
 * enabled. */
int ec_term_stderr_color(void);

/* Is standard input an interactive terminal? */
int ec_term_stdin_tty(void);

/* Handle Ctrl-C from now on: while a script runs (ec_term_set_running(1)),
 * it interrupts S (ec_interrupt); otherwise it only sets a flag that
 * ec_term_take_sigint() reads and clears. Reading input is interrupted too
 * (fgets returns NULL). */
void ec_term_catch_interrupt(ec_State *S);
void ec_term_set_running(int on);
int  ec_term_take_sigint(void);

/* A monotonic clock in milliseconds, for timing (REPL :time). */
double ec_term_now_ms(void);

#endif /* EC_CLI_TERM_H */
