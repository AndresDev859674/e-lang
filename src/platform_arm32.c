#include "platform.h"

#include "platform_internal.h"
#include "toolchain.h"

#include <stdio.h>
#include <stdlib.h>

/* ARMv7 VersatilePB: PL011 UART0 at 0x101F1000, static ELF at 0x10000.
 * Generated code follows AAPCS: r0-r3 carry call arguments, r0 is the
 * return value, r11 is the frame pointer. */

#define ARM32_HEAP_BYTES 65536

void platform_arm32_emit_program_entry(FILE *out, const char *entry_label)
{
    fprintf(out, ".data\n");
    fprintf(out, "ess_argc: .word 0\n");
    fprintf(out, "ess_argv: .word 0\n");
    fprintf(out, ".text\n");
    fprintf(out, ".global _start\n");
    fprintf(out, "_start:\n");
    fprintf(out, "    ldr sp, =0x00100000\n"); /* stack top below scratch RAM */
    fprintf(out, "    bl %s\n", entry_label);
    fprintf(out, "    b ess_exit\n");
}

void platform_arm32_emit_exit_helper(FILE *out)
{
    fprintf(out, "ess_exit:\n");
    fprintf(out, "    b ess_exit\n");
}

void platform_arm32_emit_write_helper(FILE *out)
{
    fprintf(out, "ess_sys_write:\n");
    fprintf(out, "    push {r4, r5, lr}\n");
    fprintf(out, "    mov r4, r1\n");             /* byte pointer */
    fprintf(out, "    mov r5, r2\n");             /* byte count */
    fprintf(out, "    ldr r3, =0x101F1000\n");    /* UART0 data register */
    fprintf(out, ".Lwrite_loop:\n");
    fprintf(out, "    cmp r5, #0\n");
    fprintf(out, "    beq .Lwrite_done\n");
    fprintf(out, "    ldrb r2, [r4]\n");
    fprintf(out, "    strb r2, [r3]\n");
    fprintf(out, "    add r4, r4, #1\n");
    fprintf(out, "    sub r5, r5, #1\n");
    fprintf(out, "    b .Lwrite_loop\n");
    fprintf(out, ".Lwrite_done:\n");
    fprintf(out, "    pop {r4, r5, pc}\n");
}

static void emit_unsupported(FILE *out, const char *label)
{
    fprintf(out, "%s:\n", label);
    fprintf(out, "    mov r0, #-1\n");
    fprintf(out, "    bx lr\n");
}

void platform_arm32_emit_io_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_open");
    emit_unsupported(out, "ess_sys_read");
    emit_unsupported(out, "ess_sys_close");
}

void platform_arm32_emit_net_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_socket");
    emit_unsupported(out, "ess_sys_bind");
    emit_unsupported(out, "ess_sys_listen");
    emit_unsupported(out, "ess_sys_accept");
    emit_unsupported(out, "ess_sys_setsockopt");
}

void platform_arm32_emit_process_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_run");
}

void platform_arm32_emit_arena_helpers(FILE *out)
{
    fprintf(out, ".bss\n");
    fprintf(out, "ess_heap: .space %d\n", ARM32_HEAP_BYTES);
    fprintf(out, "ess_heap_used: .word 0\n");
    fprintf(out, ".text\n");

    fprintf(out, "ess_arena_create:\n");
    fprintf(out, "    ldr r2, =ess_heap_used\n");
    fprintf(out, "    mov r3, #0\n");
    fprintf(out, "    str r3, [r2]\n");
    fprintf(out, "    ldr r0, =ess_heap\n");
    fprintf(out, "    bx lr\n");

    fprintf(out, "ess_arena_destroy:\n");
    fprintf(out, "    ldr r2, =ess_heap_used\n");
    fprintf(out, "    mov r3, #0\n");
    fprintf(out, "    str r3, [r2]\n");
    fprintf(out, "    bx lr\n");

    fprintf(out, "ess_arena_overflow:\n");
    fprintf(out, "    b ess_exit\n");
}

int platform_arm32_assemble_and_link(const char *asm_path, const char *obj_path,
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
             "arm-none-eabi-as -mcpu=cortex-a9 %s -o %s && "
             "arm-none-eabi-ld -Ttext=0x10000 %s -o %s",
             qasm, qobj, qobj, qexe);
    ok = ess_run_command(command);
    if (!ok) {
        fprintf(stderr, "essc: arm-none-eabi-as/ld failed\n");
    }

done:
    free(qasm);
    free(qobj);
    free(qexe);
    return ok;
}

const EssPlatformOps platform_arm32_ops = {
    platform_arm32_emit_program_entry,
    platform_arm32_emit_exit_helper,
    platform_arm32_emit_write_helper,
    platform_arm32_emit_io_helpers,
    platform_arm32_emit_net_helpers,
    platform_arm32_emit_process_helpers,
    platform_arm32_emit_arena_helpers,
    platform_arm32_assemble_and_link
};
