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
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
extern long syscall(long number, ...);
extern char **environ;
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <signal.h>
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

#if defined(__linux__)
/* argv vector handed to the POSIX image/fallback runners. */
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

/* Temporary artifacts are registered as they are created: the directory first,
 * then the files it holds. Both the normal completion path and a fatal signal
 * remove them in reverse order, so the directory is always last. unlink and
 * rmdir are async-signal-safe, which keeps the handler valid. */
static char g_cleanup_dir[1024];
static char g_cleanup_files[3][1024];
static volatile sig_atomic_t g_cleanup_dir_ready;
static volatile sig_atomic_t g_cleanup_file_count;
static int g_cleanup_handlers_ready;

static void cleanup_register_dir(const char *path)
{
    size_t length;

    if (g_cleanup_dir_ready || path == NULL) {
        return;
    }
    length = strlen(path);
    if (length >= sizeof(g_cleanup_dir)) {
        return;
    }
    memcpy(g_cleanup_dir, path, length + 1);
    g_cleanup_dir_ready = 1;
}

static void cleanup_register_file(const char *path)
{
    size_t length;
    sig_atomic_t slot = g_cleanup_file_count;

    if (path == NULL || path[0] == '\0' ||
        slot >= (sig_atomic_t)(sizeof(g_cleanup_files) /
                               sizeof(g_cleanup_files[0]))) {
        return;
    }
    length = strlen(path);
    if (length >= sizeof(g_cleanup_files[0])) {
        return;
    }
    memcpy(g_cleanup_files[slot], path, length + 1);
    g_cleanup_file_count = slot + 1;
}

static void cleanup_registered(void)
{
    while (g_cleanup_file_count > 0) {
        --g_cleanup_file_count;
        (void)unlink(g_cleanup_files[g_cleanup_file_count]);
    }
    if (g_cleanup_dir_ready) {
        g_cleanup_dir_ready = 0;
        (void)rmdir(g_cleanup_dir);
    }
}

static void cleanup_on_signal(int signo)
{
    cleanup_registered();
    signal(signo, SIG_DFL);
    raise(signo);
}

static void cleanup_install_handlers(void)
{
    static const int watched[] = { SIGINT, SIGTERM, SIGHUP, SIGQUIT };
    struct sigaction action;
    size_t i;

    if (g_cleanup_handlers_ready) {
        return;
    }
    memset(&action, 0, sizeof(action));
    action.sa_handler = cleanup_on_signal;
    (void)sigemptyset(&action.sa_mask);
    for (i = 0; i < sizeof(watched) / sizeof(watched[0]); ++i) {
        if (sigaction(watched[i], &action, NULL) != 0) {
            return;
        }
    }
    g_cleanup_handlers_ready = 1;
}

static int make_temp_dir(char *dir, size_t dir_size, char *err, size_t err_size)
{
    const char *base = getenv("TMPDIR");
    int n;

    cleanup_install_handlers();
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
    cleanup_register_dir(dir);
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

static int run_executable(const char *path, char *const *child_argv,
                          int *exit_status, int *exec_failed,
                          char *err, size_t err_size)
{
    int sync_pipe[2];
    pid_t pid;
    int status;
    char marker = 0;
    ssize_t watched;

    *exec_failed = 0;
    if (pipe(sync_pipe) != 0) {
        snprintf(err, err_size, "direct-run: pipe failed: %s", strerror(errno));
        return 0;
    }
    if (fcntl(sync_pipe[1], F_SETFD, FD_CLOEXEC) != 0) {
        snprintf(err, err_size,
                 "direct-run: cannot watch the program exec: %s", strerror(errno));
        close(sync_pipe[0]);
        close(sync_pipe[1]);
        return 0;
    }
    pid = fork();
    if (pid < 0) {
        snprintf(err, err_size, "direct-run: fork failed: %s", strerror(errno));
        close(sync_pipe[0]);
        close(sync_pipe[1]);
        return 0;
    }
    if (pid == 0) {
        close(sync_pipe[0]);
        execve(path, child_argv, environ);
        /* The write end closes on a successful exec, so a byte here means the
         * image could not be executed and the caller must fall back. */
        marker = 1;
        while (write(sync_pipe[1], &marker, 1) < 0 && errno == EINTR) {
        }
        _exit(127);
    }
    close(sync_pipe[1]);
    do {
        watched = read(sync_pipe[0], &marker, 1);
    } while (watched < 0 && errno == EINTR);
    close(sync_pipe[0]);
    if (watched < 0) {
        snprintf(err, err_size,
                 "direct-run: cannot watch the program exec: %s", strerror(errno));
        (void)waitpid(pid, &status, 0);
        return 0;
    }
    *exec_failed = watched > 0;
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
    int exec_failed = 0;
    int ok = 0;

    if (!make_temp_dir(dir, sizeof(dir), err, err_size)) {
        return 0;
    }
    if (!make_temp_path(exe_path, sizeof(exe_path), dir, "prog",
                        err, err_size)) {
        goto done;
    }
    cleanup_register_file(exe_path);
    if (!write_file_bytes(exe_path, image, image_len, err, err_size)) {
        goto done;
    }
    if (chmod(exe_path, 0700) != 0) {
        snprintf(err, err_size, "direct-run: cannot mark temporary program executable: %s",
                 strerror(errno));
        goto done;
    }
    if (!run_executable(exe_path, child_argv, exit_status, &exec_failed,
                        err, err_size)) {
        goto done;
    }
    if (exec_failed) {
        snprintf(err, err_size, "direct-run: cannot execute the temporary program");
        goto done;
    }
    ok = 1;

done:
    cleanup_registered();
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
        int exec_failed = 0;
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
            ok = run_executable(path, child_argv, exit_status, &exec_failed,
                                err, err_size);
        }
        close(fd);
        /* An image the kernel refuses to execute falls back to the
         * assembler/linker build instead of exiting with a bare 127. */
        if (ok && !exec_failed) {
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
    int exec_failed = 0;
    int ok = 0;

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
    cleanup_register_file(asm_path);
    cleanup_register_file(obj_path);
    cleanup_register_file(exe_path);
    if (!write_file_bytes(asm_path, asm_text, asm_len, err, err_size)) {
        goto done;
    }
    if (!platform_assemble_and_link(asm_path, obj_path, exe_path)) {
        snprintf(err, err_size, "direct-run: assembler/linker failed");
        goto done;
    }
    if (!run_executable(exe_path, child_argv, exit_status, &exec_failed,
                        err, err_size)) {
        goto done;
    }
    if (exec_failed) {
        snprintf(err, err_size, "direct-run: cannot execute the linked program");
        goto done;
    }
    ok = 1;

done:
    cleanup_registered();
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

/* Temporary executables are registered as they are created and removed in
 * reverse order on normal completion and from a signal handler, so a killed
 * run does not leave artifacts behind. */
static char g_cleanup_files[3][1024];
static volatile sig_atomic_t g_cleanup_file_count;
static int g_cleanup_handlers_ready;

static void cleanup_register_file(const char *path)
{
    size_t length;
    sig_atomic_t slot = g_cleanup_file_count;

    if (path == NULL || path[0] == '\0' ||
        slot >= (sig_atomic_t)(sizeof(g_cleanup_files) /
                               sizeof(g_cleanup_files[0]))) {
        return;
    }
    length = strlen(path);
    if (length >= sizeof(g_cleanup_files[0])) {
        return;
    }
    memcpy(g_cleanup_files[slot], path, length + 1);
    g_cleanup_file_count = slot + 1;
}

static void cleanup_registered(void)
{
    while (g_cleanup_file_count > 0) {
        --g_cleanup_file_count;
        DeleteFileA(g_cleanup_files[g_cleanup_file_count]);
    }
}

static void cleanup_on_signal(int signo)
{
    cleanup_registered();
    signal(signo, SIG_DFL);
    raise(signo);
}

static void cleanup_install_handlers(void)
{
    if (g_cleanup_handlers_ready) {
        return;
    }
    if (signal(SIGINT, cleanup_on_signal) == SIG_ERR ||
        signal(SIGTERM, cleanup_on_signal) == SIG_ERR) {
        return;
    }
    g_cleanup_handlers_ready = 1;
}

static int make_windows_temp_base(char *base, size_t base_size,
                                  char *err, size_t err_size)
{
    char tmpdir[MAX_PATH + 1];
    char unique[MAX_PATH + 1];
    DWORD n;
    char *slash;
    char *dot;

    cleanup_install_handlers();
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
    if (!CreateProcessA(exe_path, command_line, NULL, NULL, FALSE, 0,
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

    if (!make_windows_temp_base(base, sizeof(base), err, err_size)) {
        return 0;
    }
    if (!make_windows_path(exe_path, sizeof(exe_path), base, ".exe",
                           err, err_size)) {
        return 0;
    }
    cleanup_register_file(exe_path);
    if (!write_file_bytes(exe_path, image, image_len, err, err_size)) {
        goto done;
    }
    if (!run_windows_exe(exe_path, program_path, arg_count, args,
                         exit_status, err, err_size)) {
        goto done;
    }
    ok = 1;

done:
    cleanup_registered();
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
    cleanup_register_file(asm_path);
    cleanup_register_file(obj_path);
    cleanup_register_file(exe_path);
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
    cleanup_registered();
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
