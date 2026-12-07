#ifndef ESS_COMMON_H
#define ESS_COMMON_H

#include <stddef.h>

/* Tiny allocation helpers: the compiler is short-lived, so allocation
 * failure is fatal instead of being propagated through every module. */
void *ess_malloc(size_t size);
void *ess_realloc(void *ptr, size_t size);
char *ess_strndup(const char *s, size_t n);

#endif /* ESS_COMMON_H */
