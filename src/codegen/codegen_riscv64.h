#ifndef ESS_CODEGEN_RISCV64_H
#define ESS_CODEGEN_RISCV64_H

#include "ast.h"

#include <stddef.h>
#include <stdio.h>

/* Emits GNU-syntax RV64 assembly for riscv64-elf-as. Returns 1 on success. */
int codegen_riscv64(FILE *out, const Program *program, char *err, size_t err_size);

#endif /* ESS_CODEGEN_RISCV64_H */
