#ifndef ESS_TOOLCHAIN_H
#define ESS_TOOLCHAIN_H

#include <stddef.h>

/* Single-quote a path for /bin/sh: an embedded quote becomes '\''. */
char *ess_shell_quote(const char *text);

/* Returns 1 when name resolves to an executable on PATH. */
int ess_tool_available(const char *name);

/* Runs a command through /bin/sh; returns 1 when its status is zero. */
int ess_run_command(const char *command);

#endif /* ESS_TOOLCHAIN_H */
