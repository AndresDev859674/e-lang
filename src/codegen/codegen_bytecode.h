#ifndef ESS_CODEGEN_BYTECODE_H
#define ESS_CODEGEN_BYTECODE_H

#include "ast.h"
#include "bytecode.h"

#include <stddef.h>

/* Compiles the analyzed AST into the compact E// bytecode format. */
int codegen_bytecode(Bytecode *out, const Program *program,
                     char *err, size_t err_size);

#endif /* ESS_CODEGEN_BYTECODE_H */
