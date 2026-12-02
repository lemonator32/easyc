#ifndef EC_CLI_TERM_H
#define EC_CLI_TERM_H

/* Returns nonzero if diagnostics on stderr should be colored: stderr is a
 * terminal, NO_COLOR is unset, and (on Windows) VT processing could be
 * enabled. */
int ec_term_stderr_color(void);

#endif /* EC_CLI_TERM_H */
