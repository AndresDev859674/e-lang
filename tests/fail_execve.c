/* LD_PRELOAD shim for `make test-direct-run`.
 *
 * Direct-run executes its in-memory image through /proc/self/fd/N. This shim
 * refuses exactly that path, so the compiler must detect the failed exec and
 * fall back to its on-disk assembler/linker build instead of reporting a bare
 * child exit status of 127. Every other execve reaches the kernel unchanged.
 *
 * Build: cc -std=c99 -Wall -Wextra -pedantic -shared -fPIC fail_execve.c
 * Use:   LD_PRELOAD=./fail_execve.so ./essc -dr program.ess
 */
#define _GNU_SOURCE

#include <errno.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

int execve(const char *path, char *const argv[], char *const envp[])
{
    /* glibc declares path non-null, so no NULL guard is needed. */
    if (strncmp(path, "/proc/self/fd/", 14) == 0) {
        errno = ENOEXEC;
        return -1;
    }
    return (int)syscall(SYS_execve, path, argv, envp);
}
