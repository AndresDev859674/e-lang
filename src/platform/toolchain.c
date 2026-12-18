#include "toolchain.h"

#include "pe_linker.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char *ess_shell_quote(const char *text)
{
    size_t i;
    size_t extra = 0;
    size_t size;
    char *out;
    char *p;

#ifdef _WIN32
    /* cmd.exe quoting: wrap in double quotes; embedded double quotes are
     * escaped with a backslash. Windows file names cannot contain '"'. */
    for (i = 0; text[i] != '\0'; ++i) {
        extra += text[i] == '"' ? 1 : 0;
    }
    size = strlen(text) + extra + 3; /* opening/closing quote + NUL */
    out = (char *)malloc(size);
    if (out == NULL) {
        return NULL;
    }
    p = out;
    *p++ = '"';
    for (i = 0; text[i] != '\0'; ++i) {
        if (text[i] == '"') {
            *p++ = '\\';
        }
        *p++ = text[i];
    }
    *p++ = '"';
    *p = '\0';
    return out;
#else
    for (i = 0; text[i] != '\0'; ++i) {
        extra += text[i] == '\'' ? 4 : 1;
    }
    size = extra + 3; /* opening quote, closing quote, NUL */
    out = (char *)malloc(size);
    if (out == NULL) {
        return NULL;
    }
    p = out;
    *p++ = '\'';
    for (i = 0; text[i] != '\0'; ++i) {
        if (text[i] == '\'') {
            memcpy(p, "'\\''", 4);
            p += 4;
        } else {
            *p++ = text[i];
        }
    }
    *p++ = '\'';
    *p = '\0';
    return out;
#endif
}

int ess_tool_available(const char *name)
{
    char command[512];
    int status;

    if (name == NULL || name[0] == '\0') {
        return 0;
    }
#ifdef _WIN32
    snprintf(command, sizeof(command), "where %s >NUL 2>&1", name);
#else
    {
        char *quoted = ess_shell_quote(name);
        if (quoted == NULL) {
            return 0;
        }
        snprintf(command, sizeof(command), "command -v %s >/dev/null 2>&1", quoted);
        free(quoted);
    }
#endif
    status = system(command);
    return status == 0;
}

int ess_run_command(const char *command)
{
    return system(command) == 0;
}

#define ESS_MAX_LINK_ITEMS 64
static char *link_libraries[ESS_MAX_LINK_ITEMS];
static size_t link_library_count = 0;
static char *link_paths[ESS_MAX_LINK_ITEMS];
static size_t link_path_count = 0;

static char *dup_text(const char *text)
{
    size_t n = strlen(text);
    char *copy = (char *)malloc(n + 1);
    if (copy != NULL) {
        memcpy(copy, text, n + 1);
    }
    return copy;
}

void ess_add_link_library(const char *name)
{
    if (name != NULL && name[0] != '\0' &&
        link_library_count < ESS_MAX_LINK_ITEMS) {
        char *copy = dup_text(name);
        if (copy != NULL) {
            link_libraries[link_library_count++] = copy;
        }
    }
}

void ess_add_link_path(const char *path)
{
    if (path != NULL && path[0] != '\0' &&
        link_path_count < ESS_MAX_LINK_ITEMS) {
        char *copy = dup_text(path);
        if (copy != NULL) {
            link_paths[link_path_count++] = copy;
        }
    }
}

size_t ess_link_library_count(void)
{
    return link_library_count;
}

const char *ess_link_library(size_t index)
{
    return index < link_library_count ? link_libraries[index] : NULL;
}

size_t ess_link_path_count(void)
{
    return link_path_count;
}

const char *ess_link_path(size_t index)
{
    return index < link_path_count ? link_paths[index] : NULL;
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} LinkText;

static int link_text_append(LinkText *t, const char *text)
{
    size_t n = strlen(text);
    if (t->len + n + 1 > t->cap) {
        size_t cap = t->cap != 0 ? t->cap : 128;
        char *grown;
        while (cap < t->len + n + 1) {
            cap *= 2;
        }
        grown = (char *)realloc(t->data, cap);
        if (grown == NULL) {
            return 0;
        }
        t->data = grown;
        t->cap = cap;
    }
    memcpy(t->data + t->len, text, n + 1);
    t->len += n;
    return 1;
}

static int link_text_append_quoted(LinkText *t, const char *text)
{
    char *quoted = ess_shell_quote(text);
    int ok;
    if (quoted == NULL) {
        return 0;
    }
    ok = link_text_append(t, quoted);
    free(quoted);
    return ok;
}

static int link_text_append_flag(LinkText *t, const char *prefix,
                                 const char *value)
{
    size_t prefix_len = strlen(prefix);
    size_t value_len = strlen(value);
    char *flag = (char *)malloc(prefix_len + value_len + 1);
    int ok;
    if (flag == NULL) {
        return 0;
    }
    memcpy(flag, prefix, prefix_len);
    memcpy(flag + prefix_len, value, value_len + 1);
    ok = link_text_append(t, " ") && link_text_append_quoted(t, flag);
    free(flag);
    return ok;
}

static char *link_text_finish(LinkText *t)
{
    if (t->data == NULL) {
        t->data = dup_text("");
    }
    return t->data;
}

char *ess_link_library_args(void)
{
    LinkText t;
    size_t i;
    memset(&t, 0, sizeof(t));
    if (!link_text_append(&t, "")) {
        return NULL;
    }
    for (i = 0; i < link_path_count; ++i) {
        if (!link_text_append_flag(&t, "-L", link_paths[i])) {
            free(t.data);
            return NULL;
        }
    }
    for (i = 0; i < link_library_count; ++i) {
        if (!link_text_append_flag(&t, "-l", link_libraries[i])) {
            free(t.data);
            return NULL;
        }
    }
    return link_text_finish(&t);
}

char *ess_link_elf_args(int is_64)
{
    LinkText t;
    char *libs;
    memset(&t, 0, sizeof(t));
    if (!link_text_append(&t, "")) {
        return NULL;
    }
    if (link_library_count > 0) {
        if (!link_text_append(&t, " -dynamic-linker ") ||
            !link_text_append_quoted(&t, is_64
                ? "/lib64/ld-linux-x86-64.so.2"
                : "/lib/ld-linux.so.2")) {
            free(t.data);
            return NULL;
        }
    }
    libs = ess_link_library_args();
    if (libs == NULL || !link_text_append(&t, libs)) {
        free(libs);
        free(t.data);
        return NULL;
    }
    free(libs);
    return link_text_finish(&t);
}

static int linker_explicit = 0;
static EssLinkerKind linker_kind = ESS_LINKER_BUILTIN;

void ess_linker_select(EssLinkerKind kind)
{
    linker_kind = kind;
    linker_explicit = 1;
}

EssLinkerKind ess_linker_selected(void)
{
    if (!linker_explicit) {
        const char *env = getenv("ESS_LINKER");
        if (env != NULL) {
            if (strcmp(env, "ld") == 0) {
                return ESS_LINKER_LD;
            }
            if (strcmp(env, "zig") == 0) {
                return ESS_LINKER_ZIG;
            }
            if (strcmp(env, "builtin") == 0) {
                return ESS_LINKER_BUILTIN;
            }
        }
    }
    return linker_kind;
}

int ess_link_windows(const char *obj_path, const char *exe_path, int is_64,
                     char *err, size_t err_size)
{
    EssLinkerKind kind = ess_linker_selected();
    char *qobj;
    char *qexe;
    char *libs;
    char command[4096];
    int n;
    int ok;

    if (kind == ESS_LINKER_BUILTIN) {
        if (ess_link_library_count() > 0 || ess_link_path_count() > 0) {
            if (err_size > 0) {
                snprintf(err, err_size,
                         "external libraries require --linker=ld or --linker=zig");
            }
            return 0;
        }
        return pe_link_coff(obj_path, exe_path, is_64, err, err_size);
    }

    qobj = ess_shell_quote(obj_path);
    qexe = ess_shell_quote(exe_path);
    libs = ess_link_library_args();
    if (qobj == NULL || qexe == NULL || libs == NULL) {
        free(qobj);
        free(qexe);
        free(libs);
        if (err_size > 0) {
            snprintf(err, err_size, "out of memory while preparing the link command");
        }
        return 0;
    }

    if (kind == ESS_LINKER_ZIG) {
        n = snprintf(command, sizeof(command),
                     "zig cc -target %s -o %s %s%s",
                     is_64 ? "x86_64-windows-gnu" : "x86-windows-gnu",
                     qexe, qobj, libs);
    } else {
        n = snprintf(command, sizeof(command),
                     "ld -m %s -e %s -o %s %s%s",
                     is_64 ? "i386pep" : "i386pe",
                     is_64 ? "_start" : "_main", qexe, qobj, libs);
    }
    free(libs);
    if (n < 0 || (size_t)n >= sizeof(command)) {
        free(qobj);
        free(qexe);
        if (err_size > 0) {
            snprintf(err, err_size, "link command is too long");
        }
        return 0;
    }
    ok = ess_run_command(command);
    if (!ok && err_size > 0) {
        snprintf(err, err_size, "%s linker failed",
                 kind == ESS_LINKER_ZIG ? "zig" : "ld");
    }
    free(qobj);
    free(qexe);
    return ok;
}
