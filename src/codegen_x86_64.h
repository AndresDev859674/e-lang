#ifndef ESS_CODEGEN_X86_64_H
#define ESS_CODEGEN_X86_64_H

#include "ast.h"

#include <stddef.h>
#include <stdio.h>

/* Emits NASM x86-64 (elf64) assembly into out. Returns 1 on success. */
int codegen_x86_64(FILE *out, const Program *program, char *err, size_t err_size);

#endif /* ESS_CODEGEN_X86_64_H */
