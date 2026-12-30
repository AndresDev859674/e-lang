#if !defined(_WIN32)
/* mkdir() and stat() are POSIX, hidden by glibc under strict -std=c99. */
#define _POSIX_C_SOURCE 200809L
#endif

#include "common.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#if defined(_WIN32)
#include <direct.h>
#endif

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

/* '/' separates path components on every host; Windows accepts '\' too. */
static int path_separator(char c)
{
    return c == '/' || c == '\\';
}

/* 0 when the path does not exist, 1 for a directory, 2 for anything else. */
static int path_kind(const char *path)
{
#if defined(_WIN32)
    struct _stat info;
    if (_stat(path, &info) != 0) {
        return 0;
    }
    return (info.st_mode & _S_IFDIR) != 0 ? 1 : 2;
#else
    struct stat info;
    if (stat(path, &info) != 0) {
        return 0;
    }
    return S_ISDIR(info.st_mode) ? 1 : 2;
#endif
}

/* Makes path a directory, reusing one that is already there. Returns 1 when
 * the directory exists on return and 0 with a message in err otherwise. */
static int create_directory(const char *path, char *err, size_t err_size)
{
    int failure;
    int kind;

    if (path_kind(path) == 1) {
        return 1;
    }
#if defined(_WIN32)
    if (_mkdir(path) == 0) {
        return 1;
    }
#else
    if (mkdir(path, 0755) == 0) {
        return 1;
    }
#endif
    failure = errno;
    kind = path_kind(path);
    if (kind == 1) {
        return 1; /* created by someone else in the meantime */
    }
    if (kind == 2) {
        snprintf(err, err_size,
                 "cannot create output directory '%s': "
                 "a file with that name already exists", path);
        return 0;
    }
    snprintf(err, err_size, "cannot create output directory '%s': %s",
             path, strerror(failure));
    return 0;
}

/* Creates dir and every missing ancestor, visiting the path component by
 * component. Prefixes at or below start are roots that cannot be created
 * (a drive, a UNC server/share, "/"), so they are only checked. dir is
 * NUL-terminated at each visited prefix and restored afterwards. */
static int create_directory_tree(char *dir, char *err, size_t err_size)
{
    size_t len = strlen(dir);
    size_t start = 0;
    size_t i;

    if (len == 0) {
        return 1;
    }
#if defined(_WIN32)
    if (len >= 2 && dir[1] == ':') {
        start = 2; /* drive prefix, "C:" */
    } else if (path_separator(dir[0]) && path_separator(dir[1])) {
        start = 2; /* UNC: \\server\share is not ours to create */
        while (dir[start] != '\0' && !path_separator(dir[start])) {
            ++start;
        }
        while (path_separator(dir[start])) {
            ++start;
        }
        while (dir[start] != '\0' && !path_separator(dir[start])) {
            ++start;
        }
    } else if (path_separator(dir[0])) {
        start = 1; /* drive-relative root, "\dir" */
    }
#else
    if (path_separator(dir[0])) {
        start = 1; /* filesystem root */
    }
#endif

    for (i = start; ; ++i) {
        char saved;
        size_t top;

        if (dir[i] != '\0' && !path_separator(dir[i])) {
            continue;
        }
        top = i;
        while (top > 0 && path_separator(dir[top - 1])) {
            --top; /* "a//b" visits "a" twice, which is harmless */
        }
        if (top > start) {
            saved = dir[top];
            dir[top] = '\0';
            if (!create_directory(dir, err, err_size)) {
                dir[top] = saved;
                return 0;
            }
            dir[top] = saved;
        }
        if (dir[i] == '\0') {
            break;
        }
    }
    return 1;
}

int ensure_parent_dir(const char *out_path, char *err, size_t err_size)
{
    char *parent;
    size_t end;
    int ok;

    if (out_path == NULL || out_path[0] == '\0') {
        return 1;
    }
    end = strlen(out_path);
    while (end > 0 && !path_separator(out_path[end - 1])) {
        --end; /* drop the file name */
    }
    if (end == 0) {
        return 1; /* bare file name: it already sits in the current directory */
    }
    while (end > 1 && path_separator(out_path[end - 1])) {
        --end; /* drop redundant separators, but keep a root like "/" */
    }
    parent = ess_strndup(out_path, end);
    ok = create_directory_tree(parent, err, err_size);
    free(parent);
    return ok;
}
