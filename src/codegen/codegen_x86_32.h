#ifndef ESS_CODEGEN_X86_32_H
#define ESS_CODEGEN_X86_32_H

#include "ast.h"

#include <stddef.h>
#include <stdio.h>

/* Emits NASM x86-32 (elf32) assembly. Returns 1 on success. */
int codegen_x86_32(FILE *out, const Program *program, char *err, size_t err_size);

#endif /* ESS_CODEGEN_X86_32_H */
