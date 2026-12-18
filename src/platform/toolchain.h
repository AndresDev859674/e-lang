#ifndef ESS_TOOLCHAIN_H
#define ESS_TOOLCHAIN_H

#include <stddef.h>

typedef enum {
    ESS_LINKER_BUILTIN = 0,      /* in-process C99 PE/COFF linker */
    ESS_LINKER_LD,              /* GNU ld (or MinGW ld) */
    ESS_LINKER_ZIG              /* zig cc */
} EssLinkerKind;

/* Single-quote a path for /bin/sh: an embedded quote becomes '\''. */
char *ess_shell_quote(const char *text);

/* Returns 1 when name resolves to an executable on PATH. */
int ess_tool_available(const char *name);

/* Runs a command through /bin/sh; returns 1 when its status is zero. */
int ess_run_command(const char *command);

/* Linker choice: --linker=... wins, then ESS_LINKER, then the builtin. */
void ess_linker_select(EssLinkerKind kind);
EssLinkerKind ess_linker_selected(void);

/* Extra libraries and search paths collected from -l/-L (or build_link_lib). */
void ess_add_link_library(const char *name);
void ess_add_link_path(const char *path);
size_t ess_link_library_count(void);
const char *ess_link_library(size_t index);
size_t ess_link_path_count(void);
const char *ess_link_path(size_t index);

/* Shell-quoted " -l<lib>" / " -L<path>" suffix, or an empty string.
 * ess_link_elf_args also adds -dynamic-linker when libraries are present.
 * The caller frees the result. Returns NULL on allocation failure. */
char *ess_link_library_args(void);
char *ess_link_elf_args(int is_64);

/* Links a NASM COFF object into a PE32/PE32+ executable using the selected
 * linker. Returns 1 on success and fills err on failure. */
int ess_link_windows(const char *obj_path, const char *exe_path, int is_64,
                     char *err, size_t err_size);

#endif /* ESS_TOOLCHAIN_H */
