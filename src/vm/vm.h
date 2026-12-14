#ifndef ESS_VM_H
#define ESS_VM_H

#include "bytecode.h"

#include <stddef.h>

/* Executes bytecode. Returns 1 when the program terminates normally (the
 * process exit code is written to *exit_code), 0 on a VM formatting error. */
int vm_run(const Bytecode *bc, int *exit_code, char *err, size_t err_size);

#endif /* ESS_VM_H */
