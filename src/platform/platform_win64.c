#include "platform.h"

#include "platform_internal.h"
#include "toolchain.h"

#include <stdio.h>
#include <stdlib.h>

/* Windows x64 (PE+, NASM -f win64). Microsoft x64 ABI:
 *   integer arguments: RCX, RDX, R8, R9, then stack
 *   caller reserves 32 bytes of shadow space for every call
 *   caller keeps RSP 16-byte aligned immediately before CALL
 *   callee preserves RBX, RBP, RDI, RSI, RSP, R12-R15
 * Kernel32 symbols are undecorated. E// generated calls are translated to
 * this ABI by codegen_x86_64 when the win64 target is selected. */

#define WIN64_STD_OUTPUT_HANDLE (-11)
#define WIN64_STD_ERROR_HANDLE  (-12)

#define WIN64_MEM_COMMIT_RESERVE 0x3000 /* MEM_COMMIT | MEM_RESERVE */
#define WIN64_MEM_RELEASE        0x8000
#define WIN64_PAGE_READWRITE     4

#define WIN64_GENERIC_READ 0x80000000
#define WIN64_OPEN_EXISTING 3
#define WIN64_FILE_ATTRIBUTE_NORMAL 0x80
#define WIN64_FILE_SHARE_READ_WRITE 3

void platform_win64_emit_program_entry(FILE *out, const char *entry_label)
{
    /* Kernel32.dll imports (Microsoft x64, undecorated). */
    fprintf(out, "extern GetStdHandle\n");
    fprintf(out, "extern WriteFile\n");
    fprintf(out, "extern VirtualAlloc\n");
    fprintf(out, "extern VirtualFree\n");
    fprintf(out, "extern ExitProcess\n");
    fprintf(out, "extern CreateFileA\n");
    fprintf(out, "extern ReadFile\n");
    fprintf(out, "extern CloseHandle\n");
    fprintf(out, "section .data\n");
    fprintf(out, "ess_argc: dq 0\n");
    fprintf(out, "ess_argv: dq 0\n");
    fprintf(out, "section .text\n");
    fprintf(out, "global _start\n");
    fprintf(out, "_start:\n");
    fprintf(out, "    push rbp\n");
    fprintf(out, "    mov rbp, rsp\n");
    fprintf(out, "    and rsp, -16\n");
    fprintf(out, "    sub rsp, 32\n");   /* shadow space */
    fprintf(out, "    call %s\n", entry_label);
    fprintf(out, "    mov ecx, eax\n");
    fprintf(out, "    call ExitProcess\n");
    fprintf(out, ".hang:\n");
    fprintf(out, "    jmp .hang\n");
}

void platform_win64_emit_exit_helper(FILE *out)
{
    fprintf(out, "ess_exit:\n");
    /* arg1 (the exit code) arrives in rcx under the MS x64 ABI. */
    fprintf(out, "    push rbp\n");
    fprintf(out, "    mov rbp, rsp\n");
    fprintf(out, "    and rsp, -16\n");
    fprintf(out, "    sub rsp, 32\n");
    fprintf(out, "    call ExitProcess\n");
    fprintf(out, ".hang:\n");
    fprintf(out, "    jmp .hang\n");
}

void platform_win64_emit_write_helper(FILE *out)
{
    /* ess_sys_write: rcx=fd rdx=buf r8=len; returns bytes written or -1.
     * WriteFile(hFile, lpBuffer, nNumberOfBytesToWrite,
     *           lpNumberOfBytesWritten, lpOverlapped) */
    fprintf(out, "ess_sys_write:\n");
    fprintf(out, "    push rbp\n");
    fprintf(out, "    mov rbp, rsp\n");
    fprintf(out, "    push rbx\n");
    fprintf(out, "    push rsi\n");
    fprintf(out, "    push rdi\n");
    fprintf(out, "    and rsp, -16\n");
    fprintf(out, "    sub rsp, 48\n");   /* 32 shadow + 5th arg + pad + locals */

    fprintf(out, "    mov rbx, rcx\n");  /* fd */
    fprintf(out, "    mov rsi, rdx\n");  /* buffer */
    fprintf(out, "    mov rdi, r8\n");   /* length */

    fprintf(out, "    mov ecx, %d\n", WIN64_STD_OUTPUT_HANDLE); /* STD_OUTPUT_HANDLE */
    fprintf(out, "    cmp rbx, 2\n");
    fprintf(out, "    jne .stdout\n");
    fprintf(out, "    mov ecx, %d\n", WIN64_STD_ERROR_HANDLE); /* STD_ERROR_HANDLE */
    fprintf(out, ".stdout:\n");
    fprintf(out, "    call GetStdHandle\n");

    fprintf(out, "    mov rcx, rax\n");      /* hFile */
    fprintf(out, "    mov rdx, rsi\n");      /* lpBuffer */
    fprintf(out, "    mov r8, rdi\n");       /* nNumberOfBytesToWrite */
    fprintf(out, "    lea r9, [rsp + 40]\n");/* lpNumberOfBytesWritten */
    fprintf(out, "    mov qword [rsp + 32], 0\n"); /* lpOverlapped */
    fprintf(out, "    mov dword [rsp + 40], 0\n");
    fprintf(out, "    call WriteFile\n");
    fprintf(out, "    test eax, eax\n");
    fprintf(out, "    jz .fail\n");
    fprintf(out, "    mov eax, [rsp + 40]\n");
    fprintf(out, "    jmp .done\n");
    fprintf(out, ".fail:\n");
    fprintf(out, "    mov eax, -1\n");
    fprintf(out, ".done:\n");
    fprintf(out, "    lea rsp, [rbp - 24]\n");
    fprintf(out, "    pop rdi\n");
    fprintf(out, "    pop rsi\n");
    fprintf(out, "    pop rbx\n");
    fprintf(out, "    pop rbp\n");
    fprintf(out, "    ret\n");
}

void platform_win64_emit_io_helpers(FILE *out)
{
    /* Read-only files via CreateFileA; richer flag mapping is left to
     * callers. CreateFileA returns INVALID_HANDLE_VALUE (-1) on failure. */
    fprintf(out, "ess_sys_open:\n");
    fprintf(out, "    push rbp\n");
    fprintf(out, "    mov rbp, rsp\n");
    fprintf(out, "    and rsp, -16\n");
    fprintf(out, "    sub rsp, 64\n");   /* shadow + 3 stack args + pad */
    fprintf(out, "    test rdx, rdx\n");  /* only O_RDONLY supported */
    fprintf(out, "    jnz .fail\n");
    /* rcx=lpFileName already set */
    fprintf(out, "    mov edx, 0x%X\n", WIN64_GENERIC_READ); /* dwDesiredAccess */
    fprintf(out, "    mov r8d, %d\n", WIN64_FILE_SHARE_READ_WRITE);
    fprintf(out, "    xor r9d, r9d\n");   /* lpSecurityAttributes */
    fprintf(out, "    mov dword [rsp + 32], %d\n", WIN64_OPEN_EXISTING);
    fprintf(out, "    mov dword [rsp + 40], %d\n", WIN64_FILE_ATTRIBUTE_NORMAL);
    fprintf(out, "    mov qword [rsp + 48], 0\n"); /* hTemplateFile */
    fprintf(out, "    call CreateFileA\n");
    fprintf(out, "    jmp .done\n");
    fprintf(out, ".fail:\n");
    fprintf(out, "    mov eax, -1\n");
    fprintf(out, ".done:\n");
    fprintf(out, "    mov rsp, rbp\n");
    fprintf(out, "    pop rbp\n");
    fprintf(out, "    ret\n\n");

    /* ess_sys_read: rcx=handle rdx=buf r8=len; returns bytes read or -1. */
    fprintf(out, "ess_sys_read:\n");
    fprintf(out, "    push rbp\n");
    fprintf(out, "    mov rbp, rsp\n");
    fprintf(out, "    push rbx\n");
    fprintf(out, "    push rsi\n");
    fprintf(out, "    push rdi\n");
    fprintf(out, "    and rsp, -16\n");
    fprintf(out, "    sub rsp, 48\n");   /* shadow + 1 stack arg + locals */
    fprintf(out, "    mov rbx, rcx\n");
    fprintf(out, "    mov rsi, rdx\n");
    fprintf(out, "    mov rdi, r8\n");
    fprintf(out, "    mov rcx, rbx\n");
    fprintf(out, "    mov rdx, rsi\n");
    fprintf(out, "    mov r8, rdi\n");
    fprintf(out, "    lea r9, [rsp + 40]\n"); /* lpNumberOfBytesRead */
    fprintf(out, "    mov qword [rsp + 32], 0\n"); /* lpOverlapped */
    fprintf(out, "    mov dword [rsp + 40], 0\n");
    fprintf(out, "    call ReadFile\n");
    fprintf(out, "    test eax, eax\n");
    fprintf(out, "    jz .fail\n");
    fprintf(out, "    mov eax, [rsp + 40]\n");
    fprintf(out, "    jmp .done\n");
    fprintf(out, ".fail:\n");
    fprintf(out, "    mov eax, -1\n");
    fprintf(out, ".done:\n");
    fprintf(out, "    lea rsp, [rbp - 24]\n");
    fprintf(out, "    pop rdi\n");
    fprintf(out, "    pop rsi\n");
    fprintf(out, "    pop rbx\n");
    fprintf(out, "    pop rbp\n");
    fprintf(out, "    ret\n\n");

    /* ess_sys_close: rcx=handle; returns 0 or -1. */
    fprintf(out, "ess_sys_close:\n");
    fprintf(out, "    push rbp\n");
    fprintf(out, "    mov rbp, rsp\n");
    fprintf(out, "    and rsp, -16\n");
    fprintf(out, "    sub rsp, 32\n");
    fprintf(out, "    call CloseHandle\n");
    fprintf(out, "    test eax, eax\n");
    fprintf(out, "    jz .fail\n");
    fprintf(out, "    xor eax, eax\n");
    fprintf(out, "    jmp .done\n");
    fprintf(out, ".fail:\n");
    fprintf(out, "    mov eax, -1\n");
    fprintf(out, ".done:\n");
    fprintf(out, "    mov rsp, rbp\n");
    fprintf(out, "    pop rbp\n");
    fprintf(out, "    ret\n");
}

static void emit_return_minus_one(FILE *out, const char *label)
{
    fprintf(out, "%s:\n", label);
    fprintf(out, "    mov eax, -1\n");
    fprintf(out, "    ret\n\n");
}

void platform_win64_emit_net_helpers(FILE *out)
{
    /* No socket layer is bound to kernel32.dll in this target; report
     * unsupported rather than emitting non-Windows syscalls. */
    emit_return_minus_one(out, "ess_sys_socket");
    emit_return_minus_one(out, "ess_sys_bind");
    emit_return_minus_one(out, "ess_sys_listen");
    emit_return_minus_one(out, "ess_sys_accept");
    emit_return_minus_one(out, "ess_sys_setsockopt");
}

void platform_win64_emit_process_helpers(FILE *out)
{
    emit_return_minus_one(out, "ess_sys_run");
}

void platform_win64_emit_arena_helpers(FILE *out)
{
    /* VirtualAlloc(lpAddress, dwSize, flAllocationType, flProtect);
     * VirtualFree(lpAddress, dwSize, dwFreeType=MEM_RELEASE). */
    fprintf(out, "ess_arena_create:\n");
    fprintf(out, "    push rbp\n");
    fprintf(out, "    mov rbp, rsp\n");
    fprintf(out, "    and rsp, -16\n");
    fprintf(out, "    sub rsp, 32\n");
    fprintf(out, "    mov rdx, rcx\n");   /* dwSize (capacity) */
    fprintf(out, "    xor ecx, ecx\n");   /* lpAddress = NULL */
    fprintf(out, "    mov r8d, %d\n", WIN64_MEM_COMMIT_RESERVE);
    fprintf(out, "    mov r9d, %d\n", WIN64_PAGE_READWRITE);
    fprintf(out, "    call VirtualAlloc\n");
    fprintf(out, "    test rax, rax\n");
    fprintf(out, "    jnz .ok\n");
    fprintf(out, "    call ess_arena_overflow\n");
    fprintf(out, ".ok:\n");
    fprintf(out, "    mov rsp, rbp\n");
    fprintf(out, "    pop rbp\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_arena_destroy:\n");
    fprintf(out, "    push rbp\n");
    fprintf(out, "    mov rbp, rsp\n");
    fprintf(out, "    and rsp, -16\n");
    fprintf(out, "    sub rsp, 32\n");
    /* rcx=base; MEM_RELEASE requires dwSize=0. */
    fprintf(out, "    xor edx, edx\n");
    fprintf(out, "    mov r8d, %d\n", WIN64_MEM_RELEASE);
    fprintf(out, "    call VirtualFree\n");
    fprintf(out, "    mov rsp, rbp\n");
    fprintf(out, "    pop rbp\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_arena_overflow:\n");
    fprintf(out, "    push rbp\n");
    fprintf(out, "    mov rbp, rsp\n");
    fprintf(out, "    and rsp, -16\n");
    fprintf(out, "    sub rsp, 32\n");
    fprintf(out, "    mov ecx, 1\n");
    fprintf(out, "    call ExitProcess\n");
    fprintf(out, ".hang:\n");
    fprintf(out, "    jmp .hang\n");
}

int platform_win64_assemble_and_link(const char *asm_path, const char *obj_path,
                                     const char *exe_path)
{
    char *qasm = ess_shell_quote(asm_path);
    char *qobj = ess_shell_quote(obj_path);
    char command[4096];
    char err[256];
    int ok = 0;

    if (qasm == NULL || qobj == NULL) {
        fprintf(stderr, "essc: out of memory while preparing the link command\n");
        goto done;
    }
    snprintf(command, sizeof(command), "nasm -f win64 %s -o %s", qasm, qobj);
    if (!ess_run_command(command)) {
        fprintf(stderr, "essc: nasm failed for win64\n");
        goto done;
    }
    err[0] = '\0';
    ok = ess_link_windows(obj_path, exe_path, 1, err, sizeof(err));
    if (!ok) {
        fprintf(stderr, "essc: %s\n", err[0] != '\0' ? err : "PE link failed for win64");
    }

done:
    free(qasm);
    free(qobj);
    return ok;
}

const EssPlatformOps platform_win64_ops = {
    platform_win64_emit_program_entry,
    platform_win64_emit_exit_helper,
    platform_win64_emit_write_helper,
    platform_win64_emit_io_helpers,
    platform_win64_emit_net_helpers,
    platform_win64_emit_process_helpers,
    platform_win64_emit_arena_helpers,
    platform_win64_assemble_and_link
};
