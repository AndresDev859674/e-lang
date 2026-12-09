#ifndef ESS_CODEGEN_X86_16_H
#define ESS_CODEGEN_X86_16_H

#include "ast.h"

#include <stddef.h>
#include <stdio.h>

/* Emits 16-bit real-mode NASM assembly for a flat binary. Returns 1 on success. */
int codegen_x86_16(FILE *out, const Program *program, char *err, size_t err_size);

#endif /* ESS_CODEGEN_X86_16_H */
