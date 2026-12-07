#ifndef ESS_PLATFORM_H
#define ESS_PLATFORM_H

#include <stdio.h>

/* OS- and executable-format-specific output. The parser, AST, analyzer and
 * x86-64 code generator never emit system calls or choose an object format;
 * they call these hooks instead. */

/* Process entry point: calls entry_label and exits with its return value. */
void platform_emit_program_entry(FILE *out, const char *entry_label);

/* Helpers used by generated code (all syscall numbers stay in this layer). */
void platform_emit_exit_helper(FILE *out);
void platform_emit_write_helper(FILE *out);
void platform_emit_io_helpers(FILE *out);
void platform_emit_net_helpers(FILE *out);
void platform_emit_process_helpers(FILE *out);
void platform_emit_arena_helpers(FILE *out);

/* Assembles NASM output and links a native executable. Returns 1 on success. */
int platform_assemble_and_link(const char *asm_path, const char *obj_path,
                               const char *exe_path);

#endif /* ESS_PLATFORM_H */
