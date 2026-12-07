#include "platform.h"

#include <stdio.h>
#include <stdlib.h>

/* Linux x86-64 syscall numbers: write=1, mmap=9, munmap=11, exit_group=60.
 * They live only in this platform layer. */

void platform_emit_program_entry(FILE *out, const char *entry_label)
{
    fprintf(out, "section .data\n");
    fprintf(out, "ess_argc: dq 0\n");
    fprintf(out, "ess_argv: dq 0\n");
    fprintf(out, "section .text\n");
    fprintf(out, "global _start\n");
    fprintf(out, "_start:\n");
    fprintf(out, "    mov rdi, [rsp]\n");      /* raw _start: argc is on the stack */
    fprintf(out, "    mov [rel ess_argc], rdi\n");
    fprintf(out, "    lea rdi, [rsp+8]\n");    /* argv follows argc */
    fprintf(out, "    mov [rel ess_argv], rdi\n");
    fprintf(out, "    call %s\n", entry_label);
    fprintf(out, "    mov rdi, rax\n");
    fprintf(out, "    call ess_exit\n");
}

void platform_emit_exit_helper(FILE *out)
{
    fprintf(out, "ess_exit:\n");
    fprintf(out, "    mov rax, 60\n"); /* exit_group */
    fprintf(out, "    syscall\n");
}

void platform_emit_write_helper(FILE *out)
{
    fprintf(out, "ess_sys_write:\n");
    fprintf(out, "    mov rax, 1\n"); /* write */
    fprintf(out, "    syscall\n");
    fprintf(out, "    ret\n");
}

void platform_emit_io_helpers(FILE *out)
{
    /* open(path, flags): mode is always 0644 when O_CREAT is requested. */
    fprintf(out, "ess_sys_open:\n");
    fprintf(out, "    mov edx, 420\n");
    fprintf(out, "    mov eax, 2\n"); /* open */
    fprintf(out, "    syscall\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_sys_read:\n");
    fprintf(out, "    mov eax, 0\n"); /* read */
    fprintf(out, "    syscall\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_sys_close:\n");
    fprintf(out, "    mov eax, 3\n"); /* close */
    fprintf(out, "    syscall\n");
    fprintf(out, "    ret\n");
}

void platform_emit_net_helpers(FILE *out)
{
    /* Linux x86-64: socket=41, bind=49, listen=50, accept=43.
     * rdi/rsi/rdx carry the arguments, exactly like the C ABI. */
    fprintf(out, "ess_sys_socket:\n");
    fprintf(out, "    mov eax, 41\n");
    fprintf(out, "    syscall\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_sys_bind:\n");
    fprintf(out, "    mov eax, 49\n");
    fprintf(out, "    syscall\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_sys_listen:\n");
    fprintf(out, "    mov eax, 50\n");
    fprintf(out, "    syscall\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_sys_accept:\n");
    fprintf(out, "    mov eax, 43\n");
    fprintf(out, "    syscall\n");
    fprintf(out, "    ret\n\n");

    /* setsockopt(fd, level, optname, optval, optlen) = syscall 54. */
    fprintf(out, "ess_sys_setsockopt:\n");
    fprintf(out, "    mov eax, 54\n");
    fprintf(out, "    syscall\n");
    fprintf(out, "    ret\n");
}

void platform_emit_process_helpers(FILE *out)
{
    /* Runs a command through /bin/sh using fork + execve + wait4. All syscall
     * numbers stay in this platform layer. rdi = command, rax = exit status. */
    fprintf(out, "ess_sys_run:\n");
    fprintf(out, "    push rbp\n");
    fprintf(out, "    mov rbp, rsp\n");
    fprintf(out, "    push rbx\n");
    fprintf(out, "    push r12\n");
    fprintf(out, "    push r13\n");
    fprintf(out, "    push r14\n");
    fprintf(out, "    push r15\n");
    fprintf(out, "    mov r12, rdi\n");
    fprintf(out, "    mov eax, 57\n"); /* fork */
    fprintf(out, "    syscall\n");
    fprintf(out, "    test rax, rax\n");
    fprintf(out, "    js .fail\n");
    fprintf(out, "    jnz .parent\n");

    fprintf(out, "    sub rsp, 64\n");
    fprintf(out, "    mov r13, rsp\n");
    fprintf(out, "    mov rax, 0x0068732F6E69622F\n"); /* "/bin/sh\0" */
    fprintf(out, "    mov [r13], rax\n");
    fprintf(out, "    mov rax, 0x000000000000632D\n"); /* "-c\0" */
    fprintf(out, "    mov [r13+8], rax\n");
    fprintf(out, "    mov [r13+16], r13\n");
    fprintf(out, "    lea rax, [r13+8]\n");
    fprintf(out, "    mov [r13+24], rax\n");
    fprintf(out, "    mov [r13+32], r12\n");
    fprintf(out, "    mov qword [r13+40], 0\n");
    fprintf(out, "    mov qword [r13+48], 0\n");
    fprintf(out, "    mov rdi, r13\n");
    fprintf(out, "    lea rsi, [r13+16]\n");
    fprintf(out, "    lea rdx, [r13+48]\n");
    fprintf(out, "    mov eax, 59\n"); /* execve */
    fprintf(out, "    syscall\n");
    fprintf(out, "    mov edi, 127\n");
    fprintf(out, "    mov eax, 60\n"); /* exit_group */
    fprintf(out, "    syscall\n");

    fprintf(out, ".parent:\n");
    fprintf(out, "    mov r14, rax\n");
    fprintf(out, "    sub rsp, 8\n");
    fprintf(out, "    mov rsi, rsp\n");
    fprintf(out, "    xor edx, edx\n");
    fprintf(out, "    xor r10d, r10d\n");
    fprintf(out, "    mov rdi, r14\n");
    fprintf(out, "    mov eax, 61\n"); /* wait4 */
    fprintf(out, "    syscall\n");
    fprintf(out, "    mov eax, [rsp]\n");
    fprintf(out, "    add rsp, 8\n");
    fprintf(out, "    mov edx, eax\n");
    fprintf(out, "    and edx, 0x7F\n");
    fprintf(out, "    jnz .fail\n");
    fprintf(out, "    shr eax, 8\n");
    fprintf(out, "    and eax, 0xFF\n");
    fprintf(out, "    jmp .done\n");
    fprintf(out, ".fail:\n");
    fprintf(out, "    mov eax, 1\n");
    fprintf(out, ".done:\n");
    fprintf(out, "    pop r15\n");
    fprintf(out, "    pop r14\n");
    fprintf(out, "    pop r13\n");
    fprintf(out, "    pop r12\n");
    fprintf(out, "    pop rbx\n");
    fprintf(out, "    leave\n");
    fprintf(out, "    ret\n");
}

void platform_emit_arena_helpers(FILE *out)
{
    /* mmap(NULL, size, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) */
    fprintf(out, "ess_arena_create:\n");
    fprintf(out, "    mov rsi, rdi\n");       /* length */
    fprintf(out, "    xor edi, edi\n");       /* addr = NULL */
    fprintf(out, "    mov edx, 3\n");         /* PROT_READ | PROT_WRITE */
    fprintf(out, "    mov r10d, 0x22\n");     /* MAP_PRIVATE | MAP_ANONYMOUS */
    fprintf(out, "    mov r8, -1\n");         /* fd */
    fprintf(out, "    xor r9d, r9d\n");       /* offset */
    fprintf(out, "    mov eax, 9\n");         /* mmap */
    fprintf(out, "    syscall\n");
    fprintf(out, "    cmp rax, -1\n");
    fprintf(out, "    jne .ok\n");
    fprintf(out, "    mov rdi, 1\n");         /* allocation failure -> exit 1 */
    fprintf(out, "    call ess_exit\n");
    fprintf(out, ".ok:\n");
    fprintf(out, "    ret\n\n");

    /* munmap(base, size): rdi and rsi are already set by the generated code. */
    fprintf(out, "ess_arena_destroy:\n");
    fprintf(out, "    mov rax, 11\n");
    fprintf(out, "    syscall\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_arena_overflow:\n");
    fprintf(out, "    mov rdi, 1\n");
    fprintf(out, "    call ess_exit\n");
}

int platform_assemble_and_link(const char *asm_path, const char *obj_path,
                               const char *exe_path)
{
    char command[1024];
    int printed;
    int status;

    printed = snprintf(command, sizeof(command),
                       "nasm -f elf64 \"%s\" -o \"%s\" && ld \"%s\" -o \"%s\"",
                       asm_path, obj_path, obj_path, exe_path);
    if (printed < 0 || (size_t)printed >= sizeof(command)) {
        fprintf(stderr, "essc: output paths are too long to link\n");
        return 0;
    }
    status = system(command);
    if (status != 0) {
        fprintf(stderr, "essc: nasm/ld failed (status %d)\n", status);
        return 0;
    }
    return 1;
}
