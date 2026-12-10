#ifndef ESS_CODEGEN_PPC_H
#define ESS_CODEGEN_PPC_H

#include "ast.h"

#include <stddef.h>
#include <stdio.h>

/* Emits GNU-syntax PowerPC 32-bit big-endian assembly. Returns 1 on success. */
int codegen_ppc32(FILE *out, const Program *program, char *err, size_t err_size);

/* Emits GNU-syntax PowerPC 64-bit big-endian assembly. Returns 1 on success. */
int codegen_ppc64(FILE *out, const Program *program, char *err, size_t err_size);

/* Selects target byte order; PowerPC targets in this backend are
 * big-endian by default. */
void codegen_ppc_set_little_endian(int little_endian);

#endif /* ESS_CODEGEN_PPC_H */
