#ifndef ESS_EMIT_X86_64_BIN_H
#define ESS_EMIT_X86_64_BIN_H

#include <stddef.h>

/* Encodes the x86-64 assembly text produced by codegen_x86_64 into machine
 * code and writes a native executable directly, without nasm or ld.
 * is_windows selects PE32+ (win64); otherwise ELF64 (x86_64-linux).
 * Returns 1 on success, 0 with a one-line reason in err on failure. */
int emit_x86_64_bin(const char *asm_text, const char *output_path,
                    int is_windows, char *err, size_t err_size);

#endif /* ESS_EMIT_X86_64_BIN_H */
