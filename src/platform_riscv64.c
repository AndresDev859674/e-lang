#include "platform.h"

#include "platform_internal.h"
#include "toolchain.h"

#include <stdio.h>
#include <stdlib.h>

/* RV64 bare metal: NS16550 UART at 0x10000000, static ELF at 0x80000000
 * Generated code uses a0-a2 for call arguments and s0 as the frame pointer. */

#define RISCV64_HEAP_BYTES 65536

void platform_riscv64_emit_program_entry(FILE *out, const char *entry_label)
{
    fprintf(out, ".data\n");
    fprintf(out, "ess_argc: .dword 0\n");
    fprintf(out, "ess_argv: .dword 0\n");
    fprintf(out, ".text\n");
    fprintf(out, ".global _start\n");
    fprintf(out, "_start:\n");
    fprintf(out, "    li sp, 0x87F00000\n");
    fprintf(out, "    call %s\n", entry_label);
    fprintf(out, "    j ess_exit\n");
}

void platform_riscv64_emit_exit_helper(FILE *out)
{
    fprintf(out, "ess_exit:\n");
    fprintf(out, "    j ess_exit\n");
}

void platform_riscv64_emit_write_helper(FILE *out)
{
    /* NS16550 transmit holding register; no interrupt or baud setup is done
     * because QEMU's virt machine resets the UART to a usable state. */
    fprintf(out, "ess_sys_write:\n");
    fprintf(out, "    li t0, 0x10000000\n");
    fprintf(out, ".Lwrite_loop:\n");
    fprintf(out, "    beqz a2, .Lwrite_done\n");
    fprintf(out, "    lb t1, 0(a1)\n");
    fprintf(out, "    sb t1, 0(t0)\n");
    fprintf(out, "    addi a1, a1, 1\n");
    fprintf(out, "    addi a2, a2, -1\n");
    fprintf(out, "    j .Lwrite_loop\n");
    fprintf(out, ".Lwrite_done:\n");
    fprintf(out, "    ret\n");
}

static void emit_unsupported(FILE *out, const char *label)
{
    fprintf(out, "%s:\n", label);
    fprintf(out, "    li a0, -1\n");
    fprintf(out, "    ret\n");
}

void platform_riscv64_emit_io_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_open");
    emit_unsupported(out, "ess_sys_read");
    emit_unsupported(out, "ess_sys_close");
}

void platform_riscv64_emit_net_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_socket");
    emit_unsupported(out, "ess_sys_bind");
    emit_unsupported(out, "ess_sys_listen");
    emit_unsupported(out, "ess_sys_accept");
    emit_unsupported(out, "ess_sys_setsockopt");
}

void platform_riscv64_emit_process_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_run");
}

void platform_riscv64_emit_arena_helpers(FILE *out)
{
    fprintf(out, ".bss\n");
    fprintf(out, "ess_heap: .space %d\n", RISCV64_HEAP_BYTES);
    fprintf(out, "ess_heap_used: .dword 0\n");
    fprintf(out, ".text\n");

    fprintf(out, "ess_arena_create:\n");
    fprintf(out, "    la t0, ess_heap_used\n");
    fprintf(out, "    sd zero, 0(t0)\n");
    fprintf(out, "    la a0, ess_heap\n");
    fprintf(out, "    ret\n");

    fprintf(out, "ess_arena_destroy:\n");
    fprintf(out, "    la t0, ess_heap_used\n");
    fprintf(out, "    sd zero, 0(t0)\n");
    fprintf(out, "    ret\n");

    fprintf(out, "ess_arena_overflow:\n");
    fprintf(out, "    j ess_exit\n");
}

int platform_riscv64_assemble_and_link(const char *asm_path, const char *obj_path,
                                       const char *exe_path)
{
    char *qasm = ess_shell_quote(asm_path);
    char *qobj = ess_shell_quote(obj_path);
    char *qexe = ess_shell_quote(exe_path);
    char command[1024];
    const char *as = "riscv64-linux-gnu-as";
    const char *ld = "riscv64-linux-gnu-ld";
    int ok = 0;

    if (qasm == NULL || qobj == NULL || qexe == NULL) {
        fprintf(stderr, "essc: out of memory while preparing the link command\n");
        goto done;
    }
    if (!ess_tool_available(as)) {
        as = "riscv64-elf-as";
    }
    if (!ess_tool_available(ld)) {
        ld = "riscv64-elf-ld";
    }
    snprintf(command, sizeof(command),
             "%s -march=rv64imac -mabi=lp64 %s -o %s && "
             "%s -Ttext=0x80000000 %s -o %s",
             as, qasm, qobj, ld, qobj, qexe);
    ok = ess_run_command(command);
    if (!ok) {
        fprintf(stderr, "essc: RISC-V assembler/linker failed\n");
    }

done:
    free(qasm);
    free(qobj);
    free(qexe);
    return ok;
}

const EssPlatformOps platform_riscv64_ops = {
    platform_riscv64_emit_program_entry,
    platform_riscv64_emit_exit_helper,
    platform_riscv64_emit_write_helper,
    platform_riscv64_emit_io_helpers,
    platform_riscv64_emit_net_helpers,
    platform_riscv64_emit_process_helpers,
    platform_riscv64_emit_arena_helpers,
    platform_riscv64_assemble_and_link
};
