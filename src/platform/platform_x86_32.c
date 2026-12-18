#include "platform.h"

#include "platform_internal.h"
#include "toolchain.h"

#include <stdio.h>
#include <stdlib.h>

/* Linux x86-32 i386 syscall ABI: eax=number, ebx/ecx/edx/esi/edi=arguments.
 * write=4, open=5, read=3, close=6, exit=1. */

#define X86_32_HEAP_BYTES 65536

void platform_x86_32_emit_program_entry(FILE *out, const char *entry_label)
{
    fprintf(out, "section .data\n");
    fprintf(out, "ess_argc: dd 0\n");
    fprintf(out, "ess_argv: dd 0\n");
    fprintf(out, "section .text\n");
    fprintf(out, "global _start\n");
    fprintf(out, "_start:\n");
    fprintf(out, "    mov eax, [esp]\n");
    fprintf(out, "    mov [ess_argc], eax\n");
    fprintf(out, "    lea eax, [esp+4]\n");
    fprintf(out, "    mov [ess_argv], eax\n");
    fprintf(out, "    call %s\n", entry_label);
    fprintf(out, "    mov ebx, eax\n");
    fprintf(out, "    call ess_exit\n");
}

void platform_x86_32_emit_exit_helper(FILE *out)
{
    fprintf(out, "ess_exit:\n");
    fprintf(out, "    mov eax, 1\n");
    fprintf(out, "    int 0x80\n");
}

void platform_x86_32_emit_write_helper(FILE *out)
{
    fprintf(out, "ess_sys_write:\n");
    fprintf(out, "    mov eax, 4\n");
    fprintf(out, "    int 0x80\n");
    fprintf(out, "    ret\n");
}

void platform_x86_32_emit_io_helpers(FILE *out)
{
    fprintf(out, "ess_sys_open:\n");
    fprintf(out, "    mov edx, 420\n");
    fprintf(out, "    mov eax, 5\n");
    fprintf(out, "    int 0x80\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_sys_read:\n");
    fprintf(out, "    mov eax, 3\n");
    fprintf(out, "    int 0x80\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_sys_close:\n");
    fprintf(out, "    mov eax, 6\n");
    fprintf(out, "    int 0x80\n");
    fprintf(out, "    ret\n");
}

static void emit_unsupported(FILE *out, const char *label)
{
    fprintf(out, "%s:\n", label);
    fprintf(out, "    mov eax, -1\n");
    fprintf(out, "    ret\n\n");
}

void platform_x86_32_emit_net_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_socket");
    emit_unsupported(out, "ess_sys_bind");
    emit_unsupported(out, "ess_sys_listen");
    emit_unsupported(out, "ess_sys_accept");
    emit_unsupported(out, "ess_sys_setsockopt");
}

void platform_x86_32_emit_process_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_run");
}

void platform_x86_32_emit_arena_helpers(FILE *out)
{
    fprintf(out, "section .bss\n");
    fprintf(out, "ess_heap: resb %d\n", X86_32_HEAP_BYTES);
    fprintf(out, "ess_heap_used: resd 1\n");
    fprintf(out, "section .text\n");

    fprintf(out, "ess_arena_create:\n");
    fprintf(out, "    mov dword [ess_heap_used], 0\n");
    fprintf(out, "    mov eax, ess_heap\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_arena_destroy:\n");
    fprintf(out, "    mov dword [ess_heap_used], 0\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_arena_overflow:\n");
    fprintf(out, "    jmp ess_exit\n");
}

int platform_x86_32_assemble_and_link(const char *asm_path, const char *obj_path,
                                      const char *exe_path)
{
    char *qasm = ess_shell_quote(asm_path);
    char *qobj = ess_shell_quote(obj_path);
    char *qexe = ess_shell_quote(exe_path);
    char *extra = NULL;
    char *command = NULL;
    int needed;
    int ok = 0;

    if (qasm == NULL || qobj == NULL || qexe == NULL) {
        fprintf(stderr, "essc: out of memory while preparing the link command\n");
        goto done;
    }
    extra = ess_link_elf_args(0);
    if (extra == NULL) {
        fprintf(stderr, "essc: out of memory while preparing the link command\n");
        goto done;
    }
    needed = snprintf(NULL, 0,
                      "nasm -f elf32 %s -o %s && ld -m elf_i386%s %s -o %s",
                      qasm, qobj, extra, qobj, qexe);
    if (needed < 0) {
        fprintf(stderr, "essc: cannot build the link command\n");
        goto done;
    }
    command = (char *)malloc((size_t)needed + 1);
    if (command == NULL) {
        fprintf(stderr, "essc: out of memory while preparing the link command\n");
        goto done;
    }
    snprintf(command, (size_t)needed + 1,
             "nasm -f elf32 %s -o %s && ld -m elf_i386%s %s -o %s",
             qasm, qobj, extra, qobj, qexe);
    ok = ess_run_command(command);
    if (!ok) {
        fprintf(stderr, "essc: nasm/ld failed for x86_32\n");
    }

done:
    free(command);
    free(extra);
    free(qasm);
    free(qobj);
    free(qexe);
    return ok;
}

const EssPlatformOps platform_x86_32_ops = {
    platform_x86_32_emit_program_entry,
    platform_x86_32_emit_exit_helper,
    platform_x86_32_emit_write_helper,
    platform_x86_32_emit_io_helpers,
    platform_x86_32_emit_net_helpers,
    platform_x86_32_emit_process_helpers,
    platform_x86_32_emit_arena_helpers,
    platform_x86_32_assemble_and_link
};
