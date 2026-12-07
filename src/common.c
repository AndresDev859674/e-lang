#include "common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void *ess_malloc(size_t size)
{
    void *p = malloc(size == 0 ? 1 : size);
    if (p == NULL) {
        fprintf(stderr, "essc: out of memory\n");
        exit(1);
    }
    return p;
}

void *ess_realloc(void *ptr, size_t size)
{
    void *p = realloc(ptr, size == 0 ? 1 : size);
    if (p == NULL) {
        fprintf(stderr, "essc: out of memory\n");
        exit(1);
    }
    return p;
}

char *ess_strndup(const char *s, size_t n)
{
    char *copy = (char *)ess_malloc(n + 1);
    memcpy(copy, s, n);
    copy[n] = '\0';
    return copy;
}
