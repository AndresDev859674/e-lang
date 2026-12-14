#ifndef ESS_CODEGEN_ARM32_H
#define ESS_CODEGEN_ARM32_H

#include "ast.h"

#include <stddef.h>
#include <stdio.h>

/* Emits GNU-syntax ARMv7 assembly for arm-none-eabi-as. Returns 1 on success. */
int codegen_arm32(FILE *out, const Program *program, char *err, size_t err_size);

#endif /* ESS_CODEGEN_ARM32_H */
