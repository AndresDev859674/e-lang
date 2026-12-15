#include "toolchain.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#endif

static char *ess_strdup(const char *text)
{
    size_t size = strlen(text) + 1;
    char *copy = (char *)malloc(size);

    if (copy != NULL) {
        memcpy(copy, text, size);
    }
    return copy;
}

/* Windows tools and cmd.exe expect backslash separators. */
static char *ess_native_path(const char *path)
{
    char *copy = ess_strdup(path);

    if (copy != NULL) {
#ifdef _WIN32
        char *p;

        for (p = copy; *p != '\0'; ++p) {
            if (*p == '/') {
                *p = '\\';
            }
        }
#endif
    }
    return copy;
}

#ifdef _WIN32
/* Directory containing the running executable, without a trailing separator.
 * The caller owns the returned string. */
static char *ess_executable_dir(void)
{
    DWORD size = 260;
    char *path = NULL;

    for (;;) {
        char *grown = (char *)realloc(path, (size_t)size);
        DWORD length;

        if (grown == NULL) {
            free(path);
            return NULL;
        }
        path = grown;
        length = GetModuleFileNameA(NULL, path, size);
        if (length == 0) {
            free(path);
            return NULL;
        }
        if (length < size) {
            char *slash = strrchr(path, '\\');
            char *forward = strrchr(path, '/');
            char *separator = slash;

            if (forward != NULL && (separator == NULL || forward > separator)) {
                separator = forward;
            }
            if (separator == NULL) {
                free(path);
                return NULL;
            }
            *separator = '\0';
            return path;
        }
        if (size >= 32768) {
            free(path);
            return NULL;
        }
        size *= 2;
    }
}

static int ess_file_exists(const char *path)
{
    DWORD attributes = GetFileAttributesA(path);

    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}
#endif

static int ess_make_dir(const char *path)
{
#ifdef _WIN32
    if (CreateDirectoryA(path, NULL)) {
        return 1;
    }
    return GetLastError() == ERROR_ALREADY_EXISTS;
#else
    if (mkdir(path, 0777) == 0) {
        return 1;
    }
    return errno == EEXIST;
#endif
}

/* Creates path and every missing parent directory. */
static int ess_mkdir_p(const char *path)
{
    char *copy;
    char *p;
    int ok = 1;

    if (path == NULL || path[0] == '\0') {
        return 1;
    }
    copy = ess_strdup(path);
    if (copy == NULL) {
        return 0;
    }
    for (p = copy + 1; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            char saved = *p;

            *p = '\0';
            /* Skip a drive root such as "C:" and a bare separator. */
            if (!(p == copy + 2 && copy[1] == ':') &&
                !(p == copy + 1 && (copy[0] == '/' || copy[0] == '\\'))) {
                if (!ess_make_dir(copy)) {
                    ok = 0;
                    *p = saved;
                    break;
                }
            }
            *p = saved;
        }
    }
    if (ok && !ess_make_dir(copy)) {
        ok = 0;
    }
    free(copy);
    return ok;
}

/* Creates the directory that contains file_path when it is missing. */
static int ess_make_parent_dirs(const char *file_path)
{
    char *copy = ess_strdup(file_path);
    char *slash;
    char *forward;
    char *separator;
    size_t length;
    int ok;

    if (copy == NULL) {
        return 0;
    }
    slash = strrchr(copy, '\\');
    forward = strrchr(copy, '/');
    separator = slash;
    if (forward != NULL && (separator == NULL || forward > separator)) {
        separator = forward;
    }
    if (separator == NULL) {
        free(copy);
        return 1;
    }
    *separator = '\0';
    length = strlen(copy);
    if (length == 0 ||
        (length == 1 && (copy[0] == '/' || copy[0] == '\\')) ||
        (length == 2 && copy[1] == ':')) {
        free(copy);
        return 1;
    }
    ok = ess_mkdir_p(copy);
    free(copy);
    return ok;
}

/* <exe_dir>\<name> on Windows when that file exists, otherwise NULL. */
static char *ess_tool_beside_executable(const char *name)
{
#ifdef _WIN32
    char *dir = ess_executable_dir();
    char *path;
    size_t size;
    int written;

    if (dir == NULL) {
        return NULL;
    }
    size = strlen(dir) + strlen(name) + 2; /* separator + NUL */
    path = (char *)malloc(size);
    if (path != NULL) {
        written = snprintf(path, size, "%s\\%s", dir, name);
        if (written < 0 || (size_t)written >= size ||
            !ess_file_exists(path)) {
            free(path);
            path = NULL;
        }
    }
    free(dir);
    return path;
#else
    (void)name;
    return NULL;
#endif
}

/* Resolve a Windows-target tool: bundled <name>.exe beside essc.exe first,
 * then <name> on PATH. The caller owns the returned string. */
static char *ess_resolve_windows_tool(const char *name)
{
    char exe_name[64];
    char *path;
    int written;

    written = snprintf(exe_name, sizeof(exe_name), "%s.exe", name);
    if (written < 0 || (size_t)written >= sizeof(exe_name)) {
        return NULL;
    }
    path = ess_tool_beside_executable(exe_name);
    if (path != NULL) {
        return path;
    }
    if (ess_tool_available(name)) {
        return ess_strdup(name);
    }
    return NULL;
}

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
    return ess_run_command(command);
}

int ess_run_command(const char *command)
{
#ifdef _WIN32
    /* cmd.exe strips the first and last quote when a command contains more
     * than one quoted path. An extra outer pair keeps the inner quoting. */
    size_t length = strlen(command);
    char *wrapped = (char *)malloc(length + 3);
    int ok;

    if (wrapped == NULL) {
        return 0;
    }
    wrapped[0] = '"';
    memcpy(wrapped + 1, command, length);
    wrapped[length + 1] = '"';
    wrapped[length + 2] = '\0';
    ok = system(wrapped) == 0;
    free(wrapped);
    return ok;
#else
    return system(command) == 0;
#endif
}

int ess_windows_assemble_and_link(const char *asm_path, const char *obj_path,
                                  const char *exe_path, int is64)
{
    char *asm_native = ess_native_path(asm_path);
    char *obj_native = ess_native_path(obj_path);
    char *exe_native = ess_native_path(exe_path);
    char *qasm = NULL;
    char *qobj = NULL;
    char *qexe = NULL;
    char *nasm = NULL;
    char *linker = NULL;
    char *qnasm = NULL;
    char *qlinker = NULL;
    char *command = NULL;
    const char *format;
    int zig = 0;
    int needed;
    int ok = 0;

    if (asm_native == NULL || obj_native == NULL || exe_native == NULL) {
        fprintf(stderr, "essc: out of memory while preparing the link command\n");
        goto done;
    }

    qasm = ess_shell_quote(asm_native);
    qobj = ess_shell_quote(obj_native);
    qexe = ess_shell_quote(exe_native);
    if (qasm == NULL || qobj == NULL || qexe == NULL) {
        fprintf(stderr, "essc: out of memory while preparing the link command\n");
        goto done;
    }

    if (!ess_make_parent_dirs(obj_native) ||
        !ess_make_parent_dirs(exe_native)) {
        fprintf(stderr, "essc: cannot create the output directory for '%s'\n",
                exe_native);
        goto done;
    }

    nasm = ess_resolve_windows_tool("nasm");
    if (nasm == NULL) {
        fprintf(stderr,
                "essc: nasm not found (install it or place nasm.exe next to essc.exe)\n");
        goto done;
    }

    linker = ess_resolve_windows_tool("zig");
    if (linker != NULL) {
        zig = 1;
    } else {
        linker = ess_resolve_windows_tool("ld");
    }
    if (linker == NULL) {
        fprintf(stderr,
                "essc: no Windows linker found (install zig or ld, or bundle the .exe)\n");
        goto done;
    }

    qnasm = ess_shell_quote(nasm);
    qlinker = ess_shell_quote(linker);
    if (qnasm == NULL || qlinker == NULL) {
        fprintf(stderr, "essc: out of memory while preparing the link command\n");
        goto done;
    }

    if (zig && is64) {
        format = "%s -f win64 %s -o %s && "
                 "%s cc -target x86_64-windows-gnu -nostdlib -Wl,-e,main "
                 "-o %s %s -lkernel32";
    } else if (zig) {
        format = "%s -f win32 %s -o %s && "
                 "%s cc -target x86-windows-gnu -nostdlib -Wl,-e,_main "
                 "-o %s %s -lkernel32";
    } else if (is64) {
        format = "%s -f win64 %s -o %s && "
                 "%s -m i386pep -e _start -o %s %s -lkernel32";
    } else {
        format = "%s -f win32 %s -o %s && "
                 "%s -m i386pe -e _main -o %s %s -lkernel32";
    }

    needed = snprintf(NULL, 0, format, qnasm, qasm, qobj, qlinker, qexe, qobj);
    if (needed < 0) {
        fprintf(stderr, "essc: cannot build the link command\n");
        goto done;
    }
    command = (char *)malloc((size_t)needed + 1);
    if (command == NULL) {
        fprintf(stderr, "essc: out of memory while preparing the link command\n");
        goto done;
    }
    snprintf(command, (size_t)needed + 1, format,
             qnasm, qasm, qobj, qlinker, qexe, qobj);

    ok = ess_run_command(command);
    if (!ok) {
        fprintf(stderr, "essc: nasm/%s failed for win%d\n",
                zig ? "zig" : "ld", is64 ? 64 : 32);
    }

done:
    free(command);
    free(qnasm);
    free(qlinker);
    free(nasm);
    free(linker);
    free(qasm);
    free(qobj);
    free(qexe);
    free(asm_native);
    free(obj_native);
    free(exe_native);
    return ok;
}
