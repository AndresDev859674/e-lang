#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    fprintf(out, "    call ess_exit\n\n");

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

/* Wrap a path in single quotes for /bin/sh. Embedded single quotes become
 * '\'' so a crafted filename cannot terminate the quoted argument and inject
 * shell syntax. */
static char *shell_quote(const char *text)
{
    size_t i;
    size_t extra = 0;
    size_t size;
    char *out;
    char *p;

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
}

int platform_assemble_and_link(const char *asm_path, const char *obj_path,
                               const char *exe_path)
{
    char *quoted_asm = shell_quote(asm_path);
    char *quoted_obj = shell_quote(obj_path);
    char *quoted_exe = shell_quote(exe_path);
    char *command = NULL;
    int needed;
    int status;

    if (quoted_asm == NULL || quoted_obj == NULL || quoted_exe == NULL) {
        fprintf(stderr, "essc: out of memory while preparing the link command\n");
        goto fail;
    }
    needed = snprintf(NULL, 0, "nasm -f elf64 %s -o %s && ld %s -o %s",
                      quoted_asm, quoted_obj, quoted_obj, quoted_exe);
    if (needed < 0) {
        fprintf(stderr, "essc: cannot build the link command\n");
        goto fail;
    }
    command = (char *)malloc((size_t)needed + 1);
    if (command == NULL) {
        fprintf(stderr, "essc: out of memory while preparing the link command\n");
        goto fail;
    }
    snprintf(command, (size_t)needed + 1,
             "nasm -f elf64 %s -o %s && ld %s -o %s",
             quoted_asm, quoted_obj, quoted_obj, quoted_exe);

    status = system(command);
    free(command);
    free(quoted_asm);
    free(quoted_obj);
    free(quoted_exe);
    if (status != 0) {
        fprintf(stderr, "essc: nasm/ld failed (status %d)\n", status);
        return 0;
    }
    return 1;

fail:
    free(command);
    free(quoted_asm);
    free(quoted_obj);
    free(quoted_exe);
    return 0;
}
