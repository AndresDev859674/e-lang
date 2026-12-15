#ifndef ESS_TOOLCHAIN_H
#define ESS_TOOLCHAIN_H

#include <stddef.h>

/* Single-quote a path for /bin/sh: an embedded quote becomes '\''. */
char *ess_shell_quote(const char *text);

/* Returns 1 when name resolves to an executable on PATH. */
int ess_tool_available(const char *name);

/* Runs a command through /bin/sh; returns 1 when its status is zero. */
int ess_run_command(const char *command);

/* Assembles and links a Windows PE executable. is64 selects win64; otherwise
 * win32. Tools bundled beside the running essc.exe are preferred on Windows,
 * then tools found on PATH. Returns 1 when both steps succeed. */
int ess_windows_assemble_and_link(const char *asm_path, const char *obj_path,
                                  const char *exe_path, int is64);

#endif /* ESS_TOOLCHAIN_H */
