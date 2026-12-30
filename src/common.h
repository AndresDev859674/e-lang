#ifndef ESS_COMMON_H
#define ESS_COMMON_H

#include <stddef.h>

/* Tiny allocation helpers: the compiler is short-lived, so allocation
 * failure is fatal instead of being propagated through every module. */
void *ess_malloc(size_t size);
void *ess_realloc(void *ptr, size_t size);
char *ess_strndup(const char *s, size_t n);

/* Creates the parent directory of out_path and every missing ancestor, so
 * `-o build/sub/prog` works without a preceding mkdir -p. Returns 1 on
 * success; on failure returns 0 and writes a message into err. Directories
 * that already exist are fine, a path component that is a regular file is
 * not. A path with no directory part always succeeds. */
int ensure_parent_dir(const char *out_path, char *err, size_t err_size);

#endif /* ESS_COMMON_H */
