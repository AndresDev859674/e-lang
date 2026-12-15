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
    char command[4096];
    int ok;

    if (kind == ESS_LINKER_BUILTIN) {
        return pe_link_coff(obj_path, exe_path, is_64, err, err_size);
    }

    qobj = ess_shell_quote(obj_path);
    qexe = ess_shell_quote(exe_path);
    if (qobj == NULL || qexe == NULL) {
        free(qobj);
        free(qexe);
        if (err_size > 0) {
            snprintf(err, err_size, "out of memory while preparing the link command");
        }
        return 0;
    }

    if (kind == ESS_LINKER_ZIG) {
        snprintf(command, sizeof(command),
                 "zig cc -target %s -o %s %s -lkernel32",
                 is_64 ? "x86_64-windows-gnu" : "x86-windows-gnu",
                 qexe, qobj);
    } else {
        snprintf(command, sizeof(command),
                 "ld -m %s -e %s -o %s %s -lkernel32",
                 is_64 ? "i386pep" : "i386pe",
                 is_64 ? "_start" : "_main", qexe, qobj);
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
