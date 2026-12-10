#ifndef ESS_PLATFORM_H
#define ESS_PLATFORM_H

#include "target.h"

#include <stdio.h>

/* OS- and executable-format-specific output. The parser, AST, analyzer and
 * code generators never emit system calls or choose an object format;
 * they call these hooks instead. The hooks dispatch to the layer selected
 * with --target. */

typedef struct {
    void (*emit_program_entry)(FILE *out, const char *entry_label);
    void (*emit_exit_helper)(FILE *out);
    void (*emit_write_helper)(FILE *out);
    void (*emit_io_helpers)(FILE *out);
    void (*emit_net_helpers)(FILE *out);
    void (*emit_process_helpers)(FILE *out);
    void (*emit_arena_helpers)(FILE *out);
    int (*assemble_and_link)(const char *asm_path, const char *obj_path,
                             const char *exe_path);
} EssPlatformOps;

/* Selects the platform layer before code generation. */
void platform_set_target(EssTargetId target);

/* Default --target name for this host: win32/win64 on _WIN32 (MSYS2/MinGW),
 * x86_64-linux elsewhere. */
const char *platform_default_target_name(void);

/* Process entry point: calls entry_label and exits with its return value. */
void platform_emit_program_entry(FILE *out, const char *entry_label);

/* Helpers used by generated code (all syscall numbers stay in this layer). */
void platform_emit_exit_helper(FILE *out);
void platform_emit_write_helper(FILE *out);
void platform_emit_io_helpers(FILE *out);
void platform_emit_net_helpers(FILE *out);
void platform_emit_process_helpers(FILE *out);
void platform_emit_arena_helpers(FILE *out);

/* Assembles the generated text and links the target artifact. Returns 1 on
 * success. For flat binaries obj_path is ignored. */
int platform_assemble_and_link(const char *asm_path, const char *obj_path,
                               const char *exe_path);

#endif /* ESS_PLATFORM_H */
