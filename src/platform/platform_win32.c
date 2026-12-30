#include "platform.h"

#include "platform_internal.h"
#include "toolchain.h"

#include <stdio.h>
#include <stdlib.h>

/* Windows 32-bit (PE i386, NASM -f win32). Kernel32 calls follow the
 * Windows stdcall convention: arguments are pushed right-to-left, callee
 * pops them, Win32 API symbols carry a leading underscore and a @N suffix.
 * E// generated calls keep the compiler's internal register ABI; these
 * helpers translate into Win32 API calls. */

/* STD_OUTPUT_HANDLE / STD_ERROR_HANDLE */
#define WIN32_STD_OUTPUT_HANDLE (-11)
#define WIN32_STD_ERROR_HANDLE  (-12)

#define WIN32_MEM_COMMIT_RESERVE 0x3000 /* MEM_COMMIT | MEM_RESERVE */
#define WIN32_MEM_RELEASE        0x8000
#define WIN32_PAGE_READWRITE     4

#define WIN32_GENERIC_READ 0x80000000u
#define WIN32_OPEN_EXISTING 3
#define WIN32_FILE_ATTRIBUTE_NORMAL 0x80
#define WIN32_FILE_SHARE_READ_WRITE 3

void platform_win32_emit_program_entry(FILE *out, const char *entry_label)
{
    /* Kernel32.dll imports (stdcall; leading underscore + @N on i386). */
    fprintf(out, "extern _GetStdHandle@4\n");
    fprintf(out, "extern _WriteFile@20\n");
    fprintf(out, "extern _VirtualAlloc@16\n");
    fprintf(out, "extern _VirtualFree@12\n");
    fprintf(out, "extern _ExitProcess@4\n");
    fprintf(out, "extern _CreateFileA@28\n");
    fprintf(out, "extern _ReadFile@20\n");
    fprintf(out, "extern _CloseHandle@4\n");
    fprintf(out, "section .data\n");
    fprintf(out, "ess_argc: dd 0\n");
    fprintf(out, "ess_argv: dd 0\n");
    fprintf(out, "section .text\n");
    fprintf(out, "global _main\n");
    fprintf(out, "_main:\n");
    fprintf(out, "    push ebp\n");
    fprintf(out, "    mov ebp, esp\n");
    fprintf(out, "    push ebx\n");
    fprintf(out, "    push esi\n");
    fprintf(out, "    push edi\n");
    fprintf(out, "    call %s\n", entry_label);
    fprintf(out, "    push eax\n");
    fprintf(out, "    call _ExitProcess@4\n");
    /* _ExitProcess does not return; keep a guard in case it ever does. */
    fprintf(out, ".hang:\n");
    fprintf(out, "    jmp .hang\n");
}

void platform_win32_emit_exit_helper(FILE *out)
{
    fprintf(out, "ess_exit:\n");
    /* arg1 (the exit code) arrives in ebx, the first i386 argument register. */
    fprintf(out, "    push ebx\n");
    fprintf(out, "    call _ExitProcess@4\n");
    fprintf(out, ".hang:\n");
    fprintf(out, "    jmp .hang\n");
}

void platform_win32_emit_write_helper(FILE *out)
{
    /* ess_sys_write: ebx=fd ecx=buf edx=len; returns bytes written or -1.
     * WriteFile(hFile, lpBuffer, nNumberOfBytesToWrite,
     *           lpNumberOfBytesWritten, lpOverlapped) */
    fprintf(out, "ess_sys_write:\n");
    fprintf(out, "    push ebp\n");
    fprintf(out, "    mov ebp, esp\n");
    fprintf(out, "    sub esp, 4\n");       /* bytesWritten */
    fprintf(out, "    push ebx\n");
    fprintf(out, "    push esi\n");
    fprintf(out, "    push edi\n");
    fprintf(out, "    mov esi, ecx\n");     /* buffer */
    fprintf(out, "    mov edi, edx\n");     /* length */
    fprintf(out, "    mov eax, %d\n", WIN32_STD_OUTPUT_HANDLE);
    fprintf(out, "    cmp ebx, 2\n");
    fprintf(out, "    jne .stdout\n");
    fprintf(out, "    mov eax, %d\n", WIN32_STD_ERROR_HANDLE);
    fprintf(out, ".stdout:\n");
    fprintf(out, "    push eax\n");         /* stdout/stderr handle arg saved; reused below */
    fprintf(out, "    call _GetStdHandle@4\n");
    /* Rebuild WriteFile arguments in reverse order. */
    fprintf(out, "    push 0\n");           /* lpOverlapped */
    fprintf(out, "    lea ecx, [ebp-4]\n");
    fprintf(out, "    push ecx\n");         /* lpNumberOfBytesWritten */
    fprintf(out, "    push edi\n");         /* nNumberOfBytesToWrite */
    fprintf(out, "    push esi\n");         /* lpBuffer */
    fprintf(out, "    push eax\n");         /* hFile */
    fprintf(out, "    call _WriteFile@20\n");
    fprintf(out, "    test eax, eax\n");
    fprintf(out, "    jz .fail\n");
    fprintf(out, "    mov eax, [ebp-4]\n");
    fprintf(out, "    jmp .done\n");
    fprintf(out, ".fail:\n");
    fprintf(out, "    mov eax, -1\n");
    fprintf(out, ".done:\n");
    fprintf(out, "    pop edi\n");
    fprintf(out, "    pop esi\n");
    fprintf(out, "    pop ebx\n");
    fprintf(out, "    mov esp, ebp\n");
    fprintf(out, "    pop ebp\n");
    fprintf(out, "    ret\n");
}

void platform_win32_emit_io_helpers(FILE *out)
{
    /* Read-only files via CreateFileA; richer flag mapping is left to
     * callers. CreateFileA returns INVALID_HANDLE_VALUE (-1) on failure. */
    fprintf(out, "ess_sys_open:\n");
    fprintf(out, "    push ebp\n");
    fprintf(out, "    mov ebp, esp\n");
    fprintf(out, "    push ebx\n");
    fprintf(out, "    push esi\n");
    fprintf(out, "    push edi\n");
    fprintf(out, "    test ecx, ecx\n");    /* only O_RDONLY supported */
    fprintf(out, "    jnz .fail\n");
    fprintf(out, "    push 0\n");           /* hTemplateFile */
    fprintf(out, "    push %d\n", WIN32_FILE_ATTRIBUTE_NORMAL);
    fprintf(out, "    push %d\n", WIN32_OPEN_EXISTING); /* dwCreationDisposition */
    fprintf(out, "    push 0\n");           /* lpSecurityAttributes */
    fprintf(out, "    push %d\n", WIN32_FILE_SHARE_READ_WRITE);
    fprintf(out, "    push 0x%X\n", WIN32_GENERIC_READ); /* dwDesiredAccess */
    fprintf(out, "    push ebx\n");         /* lpFileName */
    fprintf(out, "    call _CreateFileA@28\n");
    fprintf(out, "    jmp .done\n");
    fprintf(out, ".fail:\n");
    fprintf(out, "    mov eax, -1\n");
    fprintf(out, ".done:\n");
    fprintf(out, "    pop edi\n");
    fprintf(out, "    pop esi\n");
    fprintf(out, "    pop ebx\n");
    fprintf(out, "    mov esp, ebp\n");
    fprintf(out, "    pop ebp\n");
    fprintf(out, "    ret\n\n");

    /* ess_sys_read: ebx=handle ecx=buf edx=len; returns bytes read or -1. */
    fprintf(out, "ess_sys_read:\n");
    fprintf(out, "    push ebp\n");
    fprintf(out, "    mov ebp, esp\n");
    fprintf(out, "    sub esp, 4\n");       /* bytesRead */
    fprintf(out, "    push ebx\n");
    fprintf(out, "    push esi\n");
    fprintf(out, "    push edi\n");
    fprintf(out, "    push 0\n");           /* lpOverlapped */
    fprintf(out, "    lea eax, [ebp-4]\n");
    fprintf(out, "    push eax\n");         /* lpNumberOfBytesRead */
    fprintf(out, "    push edx\n");         /* nNumberOfBytesToRead */
    fprintf(out, "    push ecx\n");         /* lpBuffer */
    fprintf(out, "    push ebx\n");         /* hFile */
    fprintf(out, "    call _ReadFile@20\n");
    fprintf(out, "    test eax, eax\n");
    fprintf(out, "    jz .fail\n");
    fprintf(out, "    mov eax, [ebp-4]\n");
    fprintf(out, "    jmp .done\n");
    fprintf(out, ".fail:\n");
    fprintf(out, "    mov eax, -1\n");
    fprintf(out, ".done:\n");
    fprintf(out, "    pop edi\n");
    fprintf(out, "    pop esi\n");
    fprintf(out, "    pop ebx\n");
    fprintf(out, "    mov esp, ebp\n");
    fprintf(out, "    pop ebp\n");
    fprintf(out, "    ret\n\n");

    /* ess_sys_close: ebx=handle; returns 0 or -1. */
    fprintf(out, "ess_sys_close:\n");
    fprintf(out, "    push ebp\n");
    fprintf(out, "    mov ebp, esp\n");
    fprintf(out, "    push ebx\n");
    fprintf(out, "    push esi\n");
    fprintf(out, "    push edi\n");
    fprintf(out, "    push ebx\n");
    fprintf(out, "    call _CloseHandle@4\n");
    fprintf(out, "    test eax, eax\n");
    fprintf(out, "    jz .fail\n");
    fprintf(out, "    xor eax, eax\n");
    fprintf(out, "    jmp .done\n");
    fprintf(out, ".fail:\n");
    fprintf(out, "    mov eax, -1\n");
    fprintf(out, ".done:\n");
    fprintf(out, "    pop edi\n");
    fprintf(out, "    pop esi\n");
    fprintf(out, "    pop ebx\n");
    fprintf(out, "    mov esp, ebp\n");
    fprintf(out, "    pop ebp\n");
    fprintf(out, "    ret\n");
}

static void emit_return_minus_one(FILE *out, const char *label)
{
    fprintf(out, "%s:\n", label);
    fprintf(out, "    mov eax, -1\n");
    fprintf(out, "    ret\n\n");
}

void platform_win32_emit_net_helpers(FILE *out)
{
    /* No socket layer is bound to kernel32.dll in this target; report
     * unsupported rather than emitting non-Windows syscalls. */
    emit_return_minus_one(out, "ess_sys_socket");
    emit_return_minus_one(out, "ess_sys_bind");
    emit_return_minus_one(out, "ess_sys_listen");
    emit_return_minus_one(out, "ess_sys_accept");
    emit_return_minus_one(out, "ess_sys_setsockopt");
}

void platform_win32_emit_process_helpers(FILE *out)
{
    emit_return_minus_one(out, "ess_sys_run");
}

void platform_win32_emit_arena_helpers(FILE *out)
{
    /* VirtualAlloc(lpAddress, dwSize, flAllocationType, flProtect);
     * VirtualFree(lpAddress, dwSize, dwFreeType=MEM_RELEASE). */
    fprintf(out, "ess_arena_create:\n");
    fprintf(out, "    push ebp\n");
    fprintf(out, "    mov ebp, esp\n");
    fprintf(out, "    push ebx\n");
    fprintf(out, "    push esi\n");
    fprintf(out, "    push edi\n");
    fprintf(out, "    push %d\n", WIN32_PAGE_READWRITE); /* flProtect */
    fprintf(out, "    push %d\n", WIN32_MEM_COMMIT_RESERVE);
    fprintf(out, "    push ebx\n");         /* dwSize (capacity in ebx) */
    fprintf(out, "    push 0\n");           /* lpAddress */
    fprintf(out, "    call _VirtualAlloc@16\n");
    fprintf(out, "    test eax, eax\n");
    fprintf(out, "    jnz .ok\n");
    fprintf(out, "    call ess_arena_overflow\n");
    fprintf(out, ".ok:\n");
    fprintf(out, "    pop edi\n");
    fprintf(out, "    pop esi\n");
    fprintf(out, "    pop ebx\n");
    fprintf(out, "    mov esp, ebp\n");
    fprintf(out, "    pop ebp\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_arena_destroy:\n");
    fprintf(out, "    push ebp\n");
    fprintf(out, "    mov ebp, esp\n");
    fprintf(out, "    push ebx\n");
    fprintf(out, "    push esi\n");
    fprintf(out, "    push edi\n");
    fprintf(out, "    push %d\n", WIN32_MEM_RELEASE); /* dwFreeType */
    fprintf(out, "    push 0\n");           /* dwSize must be 0 for MEM_RELEASE */
    fprintf(out, "    push ebx\n");         /* lpAddress (base in ebx) */
    fprintf(out, "    call _VirtualFree@12\n");
    fprintf(out, "    pop edi\n");
    fprintf(out, "    pop esi\n");
    fprintf(out, "    pop ebx\n");
    fprintf(out, "    mov esp, ebp\n");
    fprintf(out, "    pop ebp\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_arena_overflow:\n");
    fprintf(out, "    push 1\n");
    fprintf(out, "    call _ExitProcess@4\n");
    fprintf(out, ".hang:\n");
    fprintf(out, "    jmp .hang\n");
}

int platform_win32_assemble_and_link(const char *asm_path, const char *obj_path,
                                     const char *exe_path)
{
    char *qasm = ess_shell_quote(asm_path);
    char *qobj = ess_shell_quote(obj_path);
    /* 4 KiB holds any realistic generated command line. */
    char command[4096];
    char err[256];
    int ok = 0;

    if (qasm == NULL || qobj == NULL) {
        fprintf(stderr, "essc: out of memory while preparing the link command\n");
        goto done;
    }
    snprintf(command, sizeof(command), "nasm -f win32 %s -o %s", qasm, qobj);
    if (!ess_run_command(command)) {
        fprintf(stderr, "essc: nasm failed for win32\n");
        goto done;
    }
    err[0] = '\0';
    ok = ess_link_windows(obj_path, exe_path, 0, err, sizeof(err));
    if (!ok) {
        fprintf(stderr, "essc: %s\n", err[0] != '\0' ? err : "PE link failed for win32");
    }

done:
    free(qasm);
    free(qobj);
    return ok;
}

const EssPlatformOps platform_win32_ops = {
    platform_win32_emit_program_entry,
    platform_win32_emit_exit_helper,
    platform_win32_emit_write_helper,
    platform_win32_emit_io_helpers,
    platform_win32_emit_net_helpers,
    platform_win32_emit_process_helpers,
    platform_win32_emit_arena_helpers,
    platform_win32_assemble_and_link
};
