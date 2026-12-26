#ifndef ESS_EMIT_X86_64_BIN_H
#define ESS_EMIT_X86_64_BIN_H

#include <stddef.h>
#include <stdint.h>

/* Encodes the x86-64 assembly text produced by codegen_x86_64 into an
 * executable image in a heap buffer without touching disk.
 * is_windows selects PE32+ (win64); otherwise ELF64 (x86_64-linux).
 * On success *out_data is a malloc-owned image and *out_len its byte size.
 * Returns 1 on success, 0 with a one-line reason in err on failure. */
int emit_x86_64_bin_buffer(const char *asm_text, int is_windows,
                           uint8_t **out_data, size_t *out_len,
                           char *err, size_t err_size);

/* Same encoding, written directly to output_path without nasm or ld. */
int emit_x86_64_bin(const char *asm_text, const char *output_path,
                    int is_windows, char *err, size_t err_size);

#endif /* ESS_EMIT_X86_64_BIN_H */
