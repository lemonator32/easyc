/*
 * debug.h - `easyc debug`: an interactive command-line debugger.
 */
#ifndef EC_CLI_DEBUG_H
#define EC_CLI_DEBUG_H

#include "easyc.h"

/* Run m's main under the debugger, reading commands from standard input.
 * The state must have been created with ec_Config.debug_info and with
 * ec_cli_debug_write_err as its error sink. Returns the run's status;
 * *exit_code is main's result when it is EC_OK. */
ec_Status ec_cli_debug(ec_State *S, ec_Module *m, int *exit_code);

/* The error sink for debugged states: like ec_host_write_stderr, but quiet
 * once the user quits (no "stopped by the debugger" trace). */
void ec_cli_debug_write_err(void *ud, const char *s, size_t n);

#endif /* EC_CLI_DEBUG_H */
