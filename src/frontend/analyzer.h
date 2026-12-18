#ifndef ESS_ANALYZER_H
#define ESS_ANALYZER_H

#include "ast.h"

#include <stddef.h>

/* Static checks: names exist, arenas are not used after their scope closes,
 * alloc is only used inside an arena, moved values are not reused, and
 * @high constructs require @high mode plus an enclosing session. */
int analyzer_analyze(Program *program, char *err, size_t err_size);

/* Restricts `reg` bindings to the physical registers of the selected target. */
void analyzer_set_target(const char *name, const char *const *registers,
                         size_t count);
void analyzer_set_slot_bytes(size_t bytes);

#endif /* ESS_ANALYZER_H */
