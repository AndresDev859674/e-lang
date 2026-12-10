#ifndef ESS_CODEGEN_MIPS_H
#define ESS_CODEGEN_MIPS_H

#include "ast.h"

#include <stddef.h>
#include <stdio.h>

/* Emits GNU-syntax MIPS32 assembly. Returns 1 on success. */
int codegen_mips32(FILE *out, const Program *program, char *err, size_t err_size);

/* Emits GNU-syntax MIPS64 assembly. Returns 1 on success. */
int codegen_mips64(FILE *out, const Program *program, char *err, size_t err_size);

/* Selects target byte order for `le_*` / `be_*` swap insertion; MIPS Linux
 * targets in this backend are big-endian by default. */
void codegen_mips_set_little_endian(int little_endian);

#endif /* ESS_CODEGEN_MIPS_H */
