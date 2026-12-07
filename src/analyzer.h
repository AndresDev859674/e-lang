#ifndef ESS_ANALYZER_H
#define ESS_ANALYZER_H

#include "ast.h"

#include <stddef.h>

/* Phase 2 checks: names exist, arenas are not used after their scope closes,
 * and alloc is only used inside an arena. Type widening/raw addresses are
 * deliberately allowed; use-after-move belongs to Phase 3. */
int analyzer_analyze(const Program *program, char *err, size_t err_size);

#endif /* ESS_ANALYZER_H */
