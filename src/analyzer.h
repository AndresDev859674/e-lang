#ifndef ESS_ANALYZER_H
#define ESS_ANALYZER_H

#include "ast.h"

#include <stddef.h>

/* Static checks: names exist, arenas are not used after their scope closes,
 * alloc is only used inside an arena, moved values are not reused, and
 * @high constructs require @high mode plus an enclosing session. */
int analyzer_analyze(const Program *program, char *err, size_t err_size);

#endif /* ESS_ANALYZER_H */
