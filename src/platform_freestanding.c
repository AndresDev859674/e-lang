#include "platform.h"

#include "platform_internal.h"
#include "toolchain.h"

#include <stdio.h>
#include <stdlib.h>

/* Bare-metal x86-64: no process ABI, no syscalls. Output goes to the QEMU
 * debug port 0xE9; the arena is a static .bss region and exit is a halt loop. */

#define FREESTANDING_HEAP_BYTES 65536

void platform_freestanding_emit_program_entry(FILE *out, const char *entry_label)
{
    fprintf(out, "section .data\n");
    fprintf(out, "ess_argc: dq 0\n");
    fprintf(out, "ess_argv: dq 0\n");
    fprintf(out, "section .text\n");
    fprintf(out, "global _start\n");
    fprintf(out, "_start:\n");
    fprintf(out, "    call %s\n", entry_label);
    fprintf(out, "    jmp ess_exit\n");
}

void platform_freestanding_emit_exit_helper(FILE *out)
{
    fprintf(out, "ess_exit:\n");
    fprintf(out, "    cli\n");
    fprintf(out, ".hang:\n");
    fprintf(out, "    hlt\n");
    fprintf(out, "    jmp .hang\n");
}

void platform_freestanding_emit_write_helper(FILE *out)
{
    /* Each byte is written to port 0xE9, the standard QEMU/Bochs debug port. */
    fprintf(out, "ess_sys_write:\n");
    fprintf(out, "    push rax\n");
    fprintf(out, "    push rbx\n");
    fprintf(out, "    push rcx\n");
    fprintf(out, "    mov rcx, rdx\n");
    fprintf(out, "    mov edx, 0xE9\n");
    fprintf(out, ".loop:\n");
    fprintf(out, "    test rcx, rcx\n");
    fprintf(out, "    jz .done\n");
    fprintf(out, "    mov al, [rsi]\n");
    fprintf(out, "    out dx, al\n");
    fprintf(out, "    inc rsi\n");
    fprintf(out, "    dec rcx\n");
    fprintf(out, "    jmp .loop\n");
    fprintf(out, ".done:\n");
    fprintf(out, "    pop rcx\n");
    fprintf(out, "    pop rbx\n");
    fprintf(out, "    pop rax\n");
    fprintf(out, "    ret\n");
}

/* Firmware-free targets have no files, processes, or sockets. Every helper
 * exists so generated calls resolve, and returns -1 to the caller. */
static void emit_unsupported(FILE *out, const char *label)
{
    fprintf(out, "%s:\n", label);
    fprintf(out, "    mov rax, -1\n");
    fprintf(out, "    ret\n\n");
}

void platform_freestanding_emit_io_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_open");
    emit_unsupported(out, "ess_sys_read");
    emit_unsupported(out, "ess_sys_close");
}

void platform_freestanding_emit_net_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_socket");
    emit_unsupported(out, "ess_sys_bind");
    emit_unsupported(out, "ess_sys_listen");
    emit_unsupported(out, "ess_sys_accept");
    emit_unsupported(out, "ess_sys_setsockopt");
}

void platform_freestanding_emit_process_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_run");
}

void platform_freestanding_emit_arena_helpers(FILE *out)
{
    fprintf(out, "section .bss\n");
    fprintf(out, "ess_heap: resb %d\n", FREESTANDING_HEAP_BYTES);
    fprintf(out, "ess_heap_used: resq 1\n");
    fprintf(out, "section .text\n");

    fprintf(out, "ess_arena_create:\n");
    fprintf(out, "    mov qword [rel ess_heap_used], 0\n");
    fprintf(out, "    lea rax, [rel ess_heap]\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_arena_destroy:\n");
    fprintf(out, "    mov qword [rel ess_heap_used], 0\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_arena_overflow:\n");
    fprintf(out, "    jmp ess_exit\n\n");

    /* Session-backed @high runtime helpers. Every allocation bumps the
     * enclosing session arena; the scope-exit teardown releases it all. */
    fprintf(out, "ess_arena_alloc_ctx:\n");
    fprintf(out, "    ; rdi=size rdx=base rcx=used_ptr r8=capacity\n");
    fprintf(out, "    mov r9, [rcx]\n");       /* used */
    fprintf(out, "    mov rax, r8\n");         /* capacity */
    fprintf(out, "    sub rax, r9\n");         /* borrow means used > capacity */
    fprintf(out, "    jc ess_arena_overflow\n");
    fprintf(out, "    cmp rdi, rax\n");        /* size > remaining */
    fprintf(out, "    ja ess_arena_overflow\n");
    fprintf(out, "    lea r10, [r9 + rdi]\n"); /* new used */
    fprintf(out, "    mov [rcx], r10\n");
    fprintf(out, "    lea rax, [rdx + r9]\n"); /* base + old used */
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_str_from_bytes:\n");
    fprintf(out, "    ; rdi=src rsi=len rdx=base rcx=used_ptr r8=capacity\n");
    fprintf(out, "    push rbx\n");
    fprintf(out, "    push r12\n");
    fprintf(out, "    push r13\n");
    fprintf(out, "    push rdx\n");
    fprintf(out, "    push rcx\n");
    fprintf(out, "    push r8\n");
    fprintf(out, "    mov r12, rdi\n");      /* source bytes */
    fprintf(out, "    mov r13, rsi\n");      /* byte length */
    fprintf(out, "    mov rbx, rdx\n");      /* arena base */
    fprintf(out, "    mov rdi, 16\n");       /* str header */
    /* rdx=base rcx=used r8=capacity are already in place. */
    fprintf(out, "    call ess_arena_alloc_ctx\n");
    fprintf(out, "    mov rbx, rax\n");      /* reuse rbx for header ptr */
    fprintf(out, "    mov rdi, r13\n");
    fprintf(out, "    add rdi, 1\n");        /* room for trailing NUL */
    /* restore context for second allocation */
    fprintf(out, "    mov rdx, [rsp + 16]\n");
    fprintf(out, "    mov rcx, [rsp + 8]\n");
    fprintf(out, "    mov r8, [rsp]\n");
    fprintf(out, "    call ess_arena_alloc_ctx\n");
    fprintf(out, "    mov [rbx], rax\n");    /* byte data pointer */
    fprintf(out, "    mov [rbx + 8], r13\n");/* byte length */
    fprintf(out, "    xor rcx, rcx\n");
    fprintf(out, ".copy:\n");
    fprintf(out, "    cmp rcx, r13\n");
    fprintf(out, "    jae .done\n");
    fprintf(out, "    mov r10b, [r12 + rcx]\n");
    fprintf(out, "    mov [rax + rcx], r10b\n");
    fprintf(out, "    inc rcx\n");
    fprintf(out, "    jmp .copy\n");
    fprintf(out, ".done:\n");
    fprintf(out, "    mov byte [rax + r13], 0\n");
    fprintf(out, "    mov rax, rbx\n");
    fprintf(out, "    pop r8\n");
    fprintf(out, "    pop rcx\n");
    fprintf(out, "    pop rdx\n");
    fprintf(out, "    pop r13\n");
    fprintf(out, "    pop r12\n");
    fprintf(out, "    pop rbx\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_str_concat:\n");
    fprintf(out, "    ; rdi=left rsi=right rdx=base rcx=used_ptr r8=capacity\n");
    fprintf(out, "    push rbx\n");
    fprintf(out, "    push r12\n");
    fprintf(out, "    push r13\n");
    fprintf(out, "    push r14\n");
    fprintf(out, "    push r15\n");
    fprintf(out, "    push rdx\n");
    fprintf(out, "    push rcx\n");
    fprintf(out, "    push r8\n");
    fprintf(out, "    mov r12, rdi\n");      /* left str */
    fprintf(out, "    mov r13, rsi\n");      /* right str */
    fprintf(out, "    mov r14, [r12 + 8]\n");/* left len */
    fprintf(out, "    add r14, [r13 + 8]\n");/* total len */
    /* context rdx/rcx/r8 in place; allocate header. */
    fprintf(out, "    mov rdi, 16\n");
    fprintf(out, "    call ess_arena_alloc_ctx\n");
    fprintf(out, "    mov rbx, rax\n");      /* result header */
    fprintf(out, "    mov rdi, r14\n");
    fprintf(out, "    add rdi, 1\n");
    fprintf(out, "    mov rdx, [rsp + 16]\n");
    fprintf(out, "    mov rcx, [rsp + 8]\n");
    fprintf(out, "    mov r8, [rsp]\n");
    fprintf(out, "    call ess_arena_alloc_ctx\n");
    fprintf(out, "    mov r15, rax\n");      /* result data */
    fprintf(out, "    mov [rbx], r15\n");
    fprintf(out, "    mov [rbx + 8], r14\n");
    /* copy left bytes */
    fprintf(out, "    mov r8, [r12]\n");
    fprintf(out, "    xor rcx, rcx\n");
    fprintf(out, ".copy_left:\n");
    fprintf(out, "    cmp rcx, [r12 + 8]\n");
    fprintf(out, "    jae .left_done\n");
    fprintf(out, "    mov r10b, [r8 + rcx]\n");
    fprintf(out, "    mov [r15 + rcx], r10b\n");
    fprintf(out, "    inc rcx\n");
    fprintf(out, "    jmp .copy_left\n");
    fprintf(out, ".left_done:\n");
    /* copy right bytes after left */
    fprintf(out, "    mov r8, [r13]\n");
    fprintf(out, "    xor rcx, rcx\n");
    fprintf(out, ".copy_right:\n");
    fprintf(out, "    cmp rcx, [r13 + 8]\n");
    fprintf(out, "    jae .right_done\n");
    fprintf(out, "    mov r10b, [r8 + rcx]\n");
    /* destination offset = left_len + rcx */
    fprintf(out, "    mov r9, [r12 + 8]\n");
    fprintf(out, "    add r9, rcx\n");
    fprintf(out, "    mov [r15 + r9], r10b\n");
    fprintf(out, "    inc rcx\n");
    fprintf(out, "    jmp .copy_right\n");
    fprintf(out, ".right_done:\n");
    fprintf(out, "    mov byte [r15 + r14], 0\n");
    fprintf(out, "    mov rax, rbx\n");
    fprintf(out, "    pop r8\n");
    fprintf(out, "    pop rcx\n");
    fprintf(out, "    pop rdx\n");
    fprintf(out, "    pop r15\n");
    fprintf(out, "    pop r14\n");
    fprintf(out, "    pop r13\n");
    fprintf(out, "    pop r12\n");
    fprintf(out, "    pop rbx\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_vec_new:\n");
    fprintf(out, "    ; rdi=elem_size rdx=base rcx=used_ptr r8=capacity\n");
    fprintf(out, "    push r12\n");
    fprintf(out, "    mov r12, rdi\n");
    fprintf(out, "    mov rdi, 32\n");
    fprintf(out, "    call ess_arena_alloc_ctx\n");
    fprintf(out, "    mov qword [rax + 0], 0\n");
    fprintf(out, "    mov qword [rax + 8], 0\n");
    fprintf(out, "    mov qword [rax + 16], 0\n");
    fprintf(out, "    mov [rax + 24], r12\n");
    fprintf(out, "    pop r12\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_vec_push:\n");
    fprintf(out, "    ; rdi=vec rsi=value rdx=base rcx=used_ptr r8=capacity\n");
    fprintf(out, "    push rbx\n");
    fprintf(out, "    push r12\n");
    fprintf(out, "    push r13\n");
    fprintf(out, "    push r14\n");
    fprintf(out, "    push r15\n");
    fprintf(out, "    push rdx\n");
    fprintf(out, "    push rcx\n");
    fprintf(out, "    push r8\n");
    fprintf(out, "    mov r12, rdi\n");      /* vec header */
    fprintf(out, "    mov r13, rsi\n");      /* value */
    fprintf(out, "    mov r14, [r12 + 24]\n");/* element size */
    fprintf(out, "    mov rax, [r12 + 8]\n");/* len */
    fprintf(out, "    cmp rax, [r12 + 16]\n");/* cap */
    fprintf(out, "    jb .have_cap\n");
    /* grow: new_cap = old_cap ? old_cap*2 : 4 */
    fprintf(out, "    mov r15, [r12 + 16]\n");
    fprintf(out, "    test r15, r15\n");
    fprintf(out, "    jnz .double\n");
    fprintf(out, "    mov r15, 4\n");
    fprintf(out, "    jmp .alloc_grow\n");
    fprintf(out, ".double:\n");
    fprintf(out, "    shl r15, 1\n");
    fprintf(out, ".alloc_grow:\n");
    fprintf(out, "    mov rdi, r15\n");
    fprintf(out, "    imul rdi, r14\n");
    /* arena context */
    fprintf(out, "    mov rdx, [rsp + 16]\n");
    fprintf(out, "    mov rcx, [rsp + 8]\n");
    fprintf(out, "    mov r8, [rsp]\n");
    fprintf(out, "    call ess_arena_alloc_ctx\n");
    /* copy old payload; r10=byte_count r8=src r9=dest */
    fprintf(out, "    mov r9, rax\n");
    fprintf(out, "    mov r8, [r12]\n");
    fprintf(out, "    mov r10, [r12 + 8]\n");
    fprintf(out, "    imul r10, r14\n");
    fprintf(out, "    xor rcx, rcx\n");
    fprintf(out, ".copy:\n");
    fprintf(out, "    cmp rcx, r10\n");
    fprintf(out, "    jae .copy_done\n");
    fprintf(out, "    mov r11b, [r8 + rcx]\n");
    fprintf(out, "    mov [r9 + rcx], r11b\n");
    fprintf(out, "    inc rcx\n");
    fprintf(out, "    jmp .copy\n");
    fprintf(out, ".copy_done:\n");
    fprintf(out, "    mov [r12], r9\n");     /* new data */
    fprintf(out, "    mov [r12 + 16], r15\n");/* new cap */
    fprintf(out, ".have_cap:\n");
    /* store value at data + len*elem_size */
    fprintf(out, "    mov rax, [r12]\n");
    fprintf(out, "    mov rcx, [r12 + 8]\n");
    fprintf(out, "    imul rcx, r14\n");
    fprintf(out, "    cmp r14, 1\n");
    fprintf(out, "    je .store1\n");
    fprintf(out, "    cmp r14, 2\n");
    fprintf(out, "    je .store2\n");
    fprintf(out, "    cmp r14, 4\n");
    fprintf(out, "    je .store4\n");
    fprintf(out, "    mov [rax + rcx], r13\n");
    fprintf(out, "    jmp .pushed\n");
    fprintf(out, ".store1:\n");
    fprintf(out, "    mov [rax + rcx], r13b\n");
    fprintf(out, "    jmp .pushed\n");
    fprintf(out, ".store2:\n");
    fprintf(out, "    mov [rax + rcx], r13w\n");
    fprintf(out, "    jmp .pushed\n");
    fprintf(out, ".store4:\n");
    fprintf(out, "    mov [rax + rcx], r13d\n");
    fprintf(out, ".pushed:\n");
    fprintf(out, "    inc qword [r12 + 8]\n");
    fprintf(out, "    pop r8\n");
    fprintf(out, "    pop rcx\n");
    fprintf(out, "    pop rdx\n");
    fprintf(out, "    pop r15\n");
    fprintf(out, "    pop r14\n");
    fprintf(out, "    pop r13\n");
    fprintf(out, "    pop r12\n");
    fprintf(out, "    pop rbx\n");
    fprintf(out, "    ret\n");
}

int platform_freestanding_assemble_and_link(const char *asm_path,
                                            const char *obj_path,
                                            const char *exe_path)
{
    char *qasm = ess_shell_quote(asm_path);
    char *qobj = ess_shell_quote(obj_path);
    char *qexe = ess_shell_quote(exe_path);
    char command[1024];
    int ok = 0;

    if (qasm == NULL || qobj == NULL || qexe == NULL) {
        fprintf(stderr, "essc: out of memory while preparing the link command\n");
        goto done;
    }
    snprintf(command, sizeof(command),
             "nasm -f elf64 %s -o %s && ld %s -o %s", qasm, qobj, qobj, qexe);
    ok = ess_run_command(command);
    if (!ok) {
        fprintf(stderr, "essc: nasm/ld failed for x86_64-freestanding\n");
    }

done:
    free(qasm);
    free(qobj);
    free(qexe);
    return ok;
}

const EssPlatformOps platform_freestanding_ops = {
    platform_freestanding_emit_program_entry,
    platform_freestanding_emit_exit_helper,
    platform_freestanding_emit_write_helper,
    platform_freestanding_emit_io_helpers,
    platform_freestanding_emit_net_helpers,
    platform_freestanding_emit_process_helpers,
    platform_freestanding_emit_arena_helpers,
    platform_freestanding_assemble_and_link
};
