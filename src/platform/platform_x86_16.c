#include "platform.h"

#include "platform_internal.h"
#include "toolchain.h"

#include <stdio.h>
#include <stdlib.h>

/* 16-bit real mode: NASM flat binary, no object file. The load origin is
 * 0x100 for .COM programs and 0x7C00 for boot sectors. */

/* The arena lives outside the binary at a fixed conventional-memory address;
 * a boot sector has only 512 bytes and cannot embed a static zero region. */
#define X86_16_HEAP_ADDRESS 0x5000

static unsigned load_origin = 0x100;
static int boot_sector = 0;

void platform_x86_16_set_config(unsigned origin, int boot)
{
    load_origin = origin;
    boot_sector = boot;
}

void platform_x86_16_config(unsigned *origin, int *boot)
{
    if (origin != NULL) *origin = load_origin;
    if (boot != NULL) *boot = boot_sector;
}

void platform_x86_16_emit_program_entry(FILE *out, const char *entry_label)
{
    fprintf(out, "_start:\n");
    fprintf(out, "    jmp ess_data_end\n");
    fprintf(out, "ess_argc: dw 0\n");
    fprintf(out, "ess_argv: dw 0\n");
    fprintf(out, "ess_heap: equ %d\n", X86_16_HEAP_ADDRESS);
    fprintf(out, "ess_heap_used: dw 0\n");
    fprintf(out, "ess_data_end:\n");
    fprintf(out, "    mov ax, cs\n");
    fprintf(out, "    mov ds, ax\n");
    fprintf(out, "    call %s\n", entry_label);
    fprintf(out, "    mov cx, ax\n");   /* main's return value is the exit code */
    fprintf(out, "    jmp ess_exit\n");
}

void platform_x86_16_emit_exit_helper(FILE *out)
{
    fprintf(out, "ess_exit:\n");
    if (boot_sector) {
        fprintf(out, "    cli\n");
        fprintf(out, ".hang:\n");
        fprintf(out, "    hlt\n");
        fprintf(out, "    jmp .hang\n");
    } else {
        /* DOS AH=4C terminate with the exit code in AL; arg1 arrives in CX. */
        fprintf(out, "    mov al, cl\n");
        fprintf(out, "    mov ah, 0x4C\n");
        fprintf(out, "    int 0x21\n");
    }
}

void platform_x86_16_emit_write_helper(FILE *out)
{
    /* BIOS teletype (int 10h AH=0Eh): cx=fd (ignored), si=bytes, di=length. */
    fprintf(out, "ess_sys_write:\n");
    fprintf(out, "    push ax\n");
    fprintf(out, "    push bx\n");
    fprintf(out, "    push cx\n");
    fprintf(out, "    push si\n");
    fprintf(out, "    push di\n");
    fprintf(out, ".loop:\n");
    fprintf(out, "    test di, di\n");
    fprintf(out, "    jz .done\n");
    fprintf(out, "    mov al, [si]\n");
    fprintf(out, "    mov ah, 0x0E\n");
    fprintf(out, "    mov bx, 7\n");
    fprintf(out, "    int 0x10\n");
    fprintf(out, "    inc si\n");
    fprintf(out, "    dec di\n");
    fprintf(out, "    jmp .loop\n");
    fprintf(out, ".done:\n");
    fprintf(out, "    pop di\n");
    fprintf(out, "    pop si\n");
    fprintf(out, "    pop cx\n");
    fprintf(out, "    pop bx\n");
    fprintf(out, "    pop ax\n");
    fprintf(out, "    ret\n");
}

static void emit_unsupported(FILE *out, const char *label)
{
    fprintf(out, "%s:\n", label);
    fprintf(out, "    mov ax, -1\n");
    fprintf(out, "    ret\n");
}

void platform_x86_16_emit_io_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_open");
    emit_unsupported(out, "ess_sys_read");
    emit_unsupported(out, "ess_sys_close");
}

void platform_x86_16_emit_net_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_socket");
    emit_unsupported(out, "ess_sys_bind");
    emit_unsupported(out, "ess_sys_listen");
    emit_unsupported(out, "ess_sys_accept");
    emit_unsupported(out, "ess_sys_setsockopt");
}

void platform_x86_16_emit_process_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_run");
}

void platform_x86_16_emit_arena_helpers(FILE *out)
{
    /* The arena is a static bump region; each arena scope resets the offset. */
    fprintf(out, "ess_arena_create:\n");
    fprintf(out, "    cmp cx, 16384\n");
    fprintf(out, "    ja ess_arena_overflow\n");
    fprintf(out, "    mov word [ess_heap_used], 0\n");
    fprintf(out, "    mov ax, ess_heap\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_arena_destroy:\n");
    fprintf(out, "    mov word [ess_heap_used], 0\n");
    fprintf(out, "    ret\n\n");

    fprintf(out, "ess_arena_overflow:\n");
    fprintf(out, "    mov cx, 1\n");   /* heap overflow is a hard failure */
    fprintf(out, "    jmp ess_exit\n");

    if (boot_sector) {
        fprintf(out, "\ntimes 510-($-$$) db 0\n");
        fprintf(out, "dw 0xAA55\n");
    }
}

int platform_x86_16_assemble_and_link(const char *asm_path,
                                      const char *obj_path,
                                      const char *exe_path)
{
    char *qasm = ess_shell_quote(asm_path);
    char *qexe = ess_shell_quote(exe_path);
    char command[512];
    int ok = 0;

    (void)obj_path; /* flat binaries have no separate object file */
    if (qasm == NULL || qexe == NULL) {
        fprintf(stderr, "essc: out of memory while preparing the link command\n");
        goto done;
    }
    snprintf(command, sizeof(command), "nasm -f bin %s -o %s", qasm, qexe);
    ok = ess_run_command(command);
    if (!ok) {
        fprintf(stderr, "essc: nasm failed for x86_16\n");
    }

done:
    free(qasm);
    free(qexe);
    return ok;
}

const EssPlatformOps platform_x86_16_ops = {
    platform_x86_16_emit_program_entry,
    platform_x86_16_emit_exit_helper,
    platform_x86_16_emit_write_helper,
    platform_x86_16_emit_io_helpers,
    platform_x86_16_emit_net_helpers,
    platform_x86_16_emit_process_helpers,
    platform_x86_16_emit_arena_helpers,
    platform_x86_16_assemble_and_link
};
