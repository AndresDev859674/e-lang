#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "direct_run.h"

#include "common.h"
#include "emit_x86_64_bin.h"
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__)
#include <errno.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
extern long syscall(long number, ...);
extern char **environ;
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#if defined(__linux__) || defined(_WIN32)

static int write_file_bytes(const char *path, const void *data, size_t len,
                            char *err, size_t err_size)
{
    FILE *file = fopen(path, "wb");
    int ok;

    if (file == NULL) {
        snprintf(err, err_size,
                 "direct-run: cannot create temporary file '%s'", path);
        return 0;
    }
    ok = len == 0 || fwrite(data, 1, len, file) == len;
    if (fclose(file) != 0) {
        ok = 0;
    }
    if (!ok) {
        snprintf(err, err_size,
                 "direct-run: cannot write temporary file '%s'", path);
        return 0;
    }
    return 1;
}

static char **make_child_argv(const char *program_path, int arg_count,
                              char *const *args)
{
    char **child = (char **)ess_malloc(((size_t)arg_count + 2) * sizeof(*child));
    int i;

    child[0] = (char *)program_path;
    for (i = 0; i < arg_count; ++i) {
        child[i + 1] = args[i];
    }
    child[arg_count + 1] = NULL;
    return child;
}

#endif

int direct_run_target_supported(const EssTarget *target)
{
    if (target == NULL) {
        return 0;
    }
#ifdef _WIN32
    return target->id == ESS_TARGET_WIN32 || target->id == ESS_TARGET_WIN64;
#elif defined(__linux__)
    return target->id == ESS_TARGET_X86_64_LINUX;
#else
    return 0;
#endif
}

#if defined(__linux__)

static int make_temp_dir(char *dir, size_t dir_size, char *err, size_t err_size)
{
    const char *base = getenv("TMPDIR");
    int n;

    if (base == NULL || base[0] == '\0') {
        base = "/tmp";
    }
    n = snprintf(dir, dir_size, "%s/essc-dr-XXXXXX", base);
    if (n < 0 || (size_t)n >= dir_size) {
        snprintf(err, err_size, "direct-run: temporary path is too long");
        return 0;
    }
    if (mkdtemp(dir) == NULL) {
        snprintf(err, err_size, "direct-run: cannot create temporary directory: %s",
                 strerror(errno));
        return 0;
    }
    return 1;
}

static int make_temp_path(char *out, size_t out_size, const char *dir,
                          const char *name, char *err, size_t err_size)
{
    int n = snprintf(out, out_size, "%s/%s", dir, name);

    if (n < 0 || (size_t)n >= out_size) {
        snprintf(err, err_size, "direct-run: temporary path is too long");
        return 0;
    }
    return 1;
}

static void cleanup_temp_paths(const char *dir, const char *a,
                               const char *b, const char *c)
{
    if (c != NULL && c[0] != '\0') remove(c);
    if (b != NULL && b[0] != '\0') remove(b);
    if (a != NULL && a[0] != '\0') remove(a);
    if (dir != NULL && dir[0] != '\0') rmdir(dir);
}

static int run_executable(const char *path, char *const *child_argv,
                          int *exit_status, char *err, size_t err_size)
{
    pid_t pid = fork();
    int status;

    if (pid < 0) {
        snprintf(err, err_size, "direct-run: fork failed: %s", strerror(errno));
        return 0;
    }
    if (pid == 0) {
        execve(path, child_argv, environ);
        _exit(127);
    }
    for (;;) {
        pid_t waited = waitpid(pid, &status, 0);
        if (waited == pid) {
            break;
        }
        if (waited < 0 && errno == EINTR) {
            continue;
        }
        snprintf(err, err_size, "direct-run: waitpid failed: %s",
                 strerror(errno));
        return 0;
    }
    if (WIFEXITED(status)) {
        *exit_status = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        *exit_status = 128 + WTERMSIG(status);
    } else {
        *exit_status = 1;
    }
    return 1;
}

static int run_temp_image(const unsigned char *image, size_t image_len,
                          char *const *child_argv, int *exit_status,
                          char *err, size_t err_size)
{
    char dir[512];
    char exe_path[1024];
    int ok = 0;

    dir[0] = '\0';
    exe_path[0] = '\0';
    if (!make_temp_dir(dir, sizeof(dir), err, err_size)) {
        return 0;
    }
    if (!make_temp_path(exe_path, sizeof(exe_path), dir, "prog",
                        err, err_size)) {
        goto done;
    }
    if (!write_file_bytes(exe_path, image, image_len, err, err_size)) {
        goto done;
    }
    if (chmod(exe_path, 0700) != 0) {
        snprintf(err, err_size, "direct-run: cannot mark temporary program executable: %s",
                 strerror(errno));
        goto done;
    }
    if (!run_executable(exe_path, child_argv, exit_status, err, err_size)) {
        goto done;
    }
    ok = 1;

done:
    cleanup_temp_paths(dir, exe_path, NULL, NULL);
    return ok;
}

static int run_memory_image(const unsigned char *image, size_t image_len,
                            char *const *child_argv, int *exit_status,
                            char *err, size_t err_size)
{
#ifdef SYS_memfd_create
    int fd = (int)syscall(SYS_memfd_create, "ess_dr", 1u);

    if (fd >= 0) {
        char path[64];
        size_t offset = 0;
        int ok = 1;

        while (offset < image_len) {
            ssize_t written = write(fd, image + offset, image_len - offset);
            if (written < 0) {
                if (errno == EINTR) {
                    continue;
                }
                ok = 0;
                break;
            }
            if (written == 0) {
                ok = 0;
                break;
            }
            offset += (size_t)written;
        }
        if (ok) {
            snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
            ok = run_executable(path, child_argv, exit_status, err, err_size);
        }
        close(fd);
        if (ok) {
            return 1;
        }
    }
#endif
    return run_temp_image(image, image_len, child_argv, exit_status,
                          err, err_size);
}

static int run_asm_fallback(const char *asm_text, size_t asm_len,
                            char *const *child_argv, int *exit_status,
                            char *err, size_t err_size)
{
    char dir[512];
    char asm_path[1024];
    char obj_path[1024];
    char exe_path[1024];
    int ok = 0;

    dir[0] = '\0';
    asm_path[0] = '\0';
    obj_path[0] = '\0';
    exe_path[0] = '\0';
    if (!make_temp_dir(dir, sizeof(dir), err, err_size)) {
        return 0;
    }
    if (!make_temp_path(asm_path, sizeof(asm_path), dir, "prog.asm",
                        err, err_size) ||
        !make_temp_path(obj_path, sizeof(obj_path), dir, "prog.o",
                        err, err_size) ||
        !make_temp_path(exe_path, sizeof(exe_path), dir, "prog",
                        err, err_size)) {
        goto done;
    }
    if (!write_file_bytes(asm_path, asm_text, asm_len, err, err_size)) {
        goto done;
    }
    if (!platform_assemble_and_link(asm_path, obj_path, exe_path)) {
        snprintf(err, err_size, "direct-run: assembler/linker failed");
        goto done;
    }
    if (!run_executable(exe_path, child_argv, exit_status, err, err_size)) {
        goto done;
    }
    ok = 1;

done:
    cleanup_temp_paths(dir, asm_path, obj_path, exe_path);
    return ok;
}

int direct_run_execute(const EssTarget *target, const char *asm_text,
                       size_t asm_len, const char *program_path,
                       int arg_count, char *const *args,
                       int *exit_status, char *err, size_t err_size)
{
    char **child_argv;
    unsigned char *image = NULL;
    size_t image_len = 0;
    char encode_err[256];
    int ok;

    if (!direct_run_target_supported(target)) {
        snprintf(err, err_size,
                 "direct-run is not supported for target '%s' on this host",
                 target != NULL ? target->name : "unknown");
        return 0;
    }
    child_argv = make_child_argv(program_path, arg_count, args);
    encode_err[0] = '\0';
    if (emit_x86_64_bin_buffer(asm_text, 0, (uint8_t **)&image, &image_len,
                               encode_err, sizeof(encode_err))) {
        ok = run_memory_image(image, image_len, child_argv, exit_status,
                              err, err_size);
        free(image);
    } else {
        ok = run_asm_fallback(asm_text, asm_len, child_argv, exit_status,
                              err, err_size);
    }
    free(child_argv);
    return ok;
}

#elif defined(_WIN32)

static int make_windows_temp_base(char *base, size_t base_size,
                                  char *err, size_t err_size)
{
    char tmpdir[MAX_PATH + 1];
    char unique[MAX_PATH + 1];
    DWORD n;
    char *slash;
    char *dot;

    n = GetTempPathA((DWORD)sizeof(tmpdir), tmpdir);
    if (n == 0 || n >= (DWORD)sizeof(tmpdir)) {
        snprintf(err, err_size, "direct-run: cannot query temporary directory");
        return 0;
    }
    if (GetTempFileNameA(tmpdir, "ess", 0, unique) == 0) {
        snprintf(err, err_size,
                 "direct-run: cannot create temporary name (error %lu)",
                 (unsigned long)GetLastError());
        return 0;
    }
    DeleteFileA(unique);
    slash = strrchr(unique, '\\');
    dot = strrchr(unique, '.');
    if (dot != NULL && (slash == NULL || dot > slash)) {
        *dot = '\0';
    }
    if (strlen(unique) + 8 >= base_size) {
        snprintf(err, err_size, "direct-run: temporary path is too long");
        return 0;
    }
    snprintf(base, base_size, "%s", unique);
    return 1;
}

static int make_windows_path(char *out, size_t out_size, const char *base,
                             const char *suffix, char *err, size_t err_size)
{
    int n = snprintf(out, out_size, "%s%s", base, suffix);

    if (n < 0 || (size_t)n >= out_size) {
        snprintf(err, err_size, "direct-run: temporary path is too long");
        return 0;
    }
    return 1;
}

static char *quote_windows_arg(char *p, const char *arg)
{
    const char *s = arg;

    *p++ = '"';
    for (;;) {
        size_t slashes = 0;
        size_t i;

        while (*s == '\\') {
            ++s;
            ++slashes;
        }
        if (*s == '"') {
            for (i = 0; i < slashes * 2 + 1; ++i) {
                *p++ = '\\';
            }
            *p++ = '"';
            ++s;
        } else if (*s == '\0') {
            for (i = 0; i < slashes * 2; ++i) {
                *p++ = '\\';
            }
            *p++ = '"';
            break;
        } else {
            for (i = 0; i < slashes; ++i) {
                *p++ = '\\';
            }
            *p++ = *s++;
        }
    }
    return p;
}

static char *make_windows_command_line(const char *program_path,
                                       int arg_count, char *const *args)
{
    size_t size = 2 + strlen(program_path) * 2 + 3;
    char *line;
    char *p;
    int i;

    for (i = 0; i < arg_count; ++i) {
        size += 1 + strlen(args[i]) * 2 + 3;
    }
    line = (char *)ess_malloc(size);
    p = quote_windows_arg(line, program_path);
    for (i = 0; i < arg_count; ++i) {
        *p++ = ' ';
        p = quote_windows_arg(p, args[i]);
    }
    *p = '\0';
    return line;
}

static int run_windows_exe(const char *exe_path, const char *program_path,
                           int arg_count, char *const *args,
                           int *exit_status, char *err, size_t err_size)
{
    char *command_line = make_windows_command_line(program_path, arg_count, args);
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD status = 1;

    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    if (!CreateProcessA(exe_path, command_line, NULL, NULL, TRUE, 0,
                        NULL, NULL, &si, &pi)) {
        snprintf(err, err_size,
                 "direct-run: CreateProcess failed (error %lu)",
                 (unsigned long)GetLastError());
        free(command_line);
        return 0;
    }
    free(command_line);
    WaitForSingleObject(pi.hProcess, INFINITE);
    if (!GetExitCodeProcess(pi.hProcess, &status)) {
        status = 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    *exit_status = (int)status;
    return 1;
}

static int run_windows_image(const unsigned char *image, size_t image_len,
                             const char *program_path, int arg_count,
                             char *const *args, int *exit_status,
                             char *err, size_t err_size)
{
    char base[1024];
    char exe_path[1024];
    int ok = 0;

    base[0] = '\0';
    exe_path[0] = '\0';
    if (!make_windows_temp_base(base, sizeof(base), err, err_size)) {
        return 0;
    }
    if (!make_windows_path(exe_path, sizeof(exe_path), base, ".exe",
                           err, err_size)) {
        return 0;
    }
    if (!write_file_bytes(exe_path, image, image_len, err, err_size)) {
        goto done;
    }
    if (!run_windows_exe(exe_path, program_path, arg_count, args,
                         exit_status, err, err_size)) {
        goto done;
    }
    ok = 1;

done:
    if (exe_path[0] != '\0') {
        DeleteFileA(exe_path);
    }
    return ok;
}

static int run_windows_asm_fallback(const char *asm_text, size_t asm_len,
                                    const char *program_path, int arg_count,
                                    char *const *args, int *exit_status,
                                    char *err, size_t err_size)
{
    char base[1024];
    char asm_path[1024];
    char obj_path[1024];
    char exe_path[1024];
    int ok = 0;

    base[0] = '\0';
    asm_path[0] = '\0';
    obj_path[0] = '\0';
    exe_path[0] = '\0';
    if (!make_windows_temp_base(base, sizeof(base), err, err_size)) {
        return 0;
    }
    if (!make_windows_path(asm_path, sizeof(asm_path), base, ".asm",
                           err, err_size) ||
        !make_windows_path(obj_path, sizeof(obj_path), base, ".obj",
                           err, err_size) ||
        !make_windows_path(exe_path, sizeof(exe_path), base, ".exe",
                           err, err_size)) {
        return 0;
    }
    if (!write_file_bytes(asm_path, asm_text, asm_len, err, err_size)) {
        goto done;
    }
    if (!platform_assemble_and_link(asm_path, obj_path, exe_path)) {
        snprintf(err, err_size, "direct-run: assembler/linker failed");
        goto done;
    }
    if (!run_windows_exe(exe_path, program_path, arg_count, args,
                         exit_status, err, err_size)) {
        goto done;
    }
    ok = 1;

done:
    if (exe_path[0] != '\0') DeleteFileA(exe_path);
    if (obj_path[0] != '\0') DeleteFileA(obj_path);
    if (asm_path[0] != '\0') DeleteFileA(asm_path);
    return ok;
}

int direct_run_execute(const EssTarget *target, const char *asm_text,
                       size_t asm_len, const char *program_path,
                       int arg_count, char *const *args,
                       int *exit_status, char *err, size_t err_size)
{
    if (!direct_run_target_supported(target)) {
        snprintf(err, err_size,
                 "direct-run is not supported for target '%s' on this host",
                 target != NULL ? target->name : "unknown");
        return 0;
    }
    if (target->id == ESS_TARGET_WIN64) {
        uint8_t *image = NULL;
        size_t image_len = 0;
        char encode_err[256];

        encode_err[0] = '\0';
        if (emit_x86_64_bin_buffer(asm_text, 1, &image, &image_len,
                                   encode_err, sizeof(encode_err))) {
            int ok = run_windows_image(image, image_len, program_path,
                                       arg_count, args, exit_status,
                                       err, err_size);
            free(image);
            return ok;
        }
    }
    return run_windows_asm_fallback(asm_text, asm_len, program_path,
                                    arg_count, args, exit_status,
                                    err, err_size);
}

#else

int direct_run_execute(const EssTarget *target, const char *asm_text,
                       size_t asm_len, const char *program_path,
                       int arg_count, char *const *args,
                       int *exit_status, char *err, size_t err_size)
{
    (void)target;
    (void)asm_text;
    (void)asm_len;
    (void)program_path;
    (void)arg_count;
    (void)args;
    (void)exit_status;
    snprintf(err, err_size, "direct-run is not supported on this host");
    return 0;
}

#endif
