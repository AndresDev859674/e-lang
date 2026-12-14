#include "platform.h"

#include "platform_internal.h"
#include "toolchain.h"

#include <stdio.h>
#include <stdlib.h>

/* Linux MIPS platform layer for MIPS32 (o32, big-endian) and MIPS64
 * (n64, big-endian). Syscall numbers are Linux MIPS __NR_*; syscall
 * arguments are $a0-$a3, result $v0, error flag $a3. */

#define MIPS_HEAP_BYTES 65536

/* MIPS32 o32 Linux syscall base 4000; MIPS64 n64 base 5000. */
#define NR32_EXIT  4001
#define NR32_READ  4003
#define NR32_WRITE 4004
#define NR32_OPEN  4005
#define NR32_CLOSE 4006

#define NR64_EXIT  5001
#define NR64_READ  5003
#define NR64_WRITE 5004
#define NR64_OPEN  5005
#define NR64_CLOSE 5006

static void emit_program_entry_bits(FILE *out, const char *entry_label,
                                    int is_64)
{
    const char *la_op = is_64 ? "dla" : "la";
    const char *ld_op = is_64 ? "ld" : "lw";
    const char *sd_op = is_64 ? "sd" : "sw";
    const char *addi_op = is_64 ? "daddiu" : "addiu";

    fprintf(out, ".data\n");
    fprintf(out, "ess_argc: %s 0\n", is_64 ? ".dword" : ".word");
    fprintf(out, "ess_argv: %s 0\n", is_64 ? ".dword" : ".word");
    fprintf(out, ".text\n");
    fprintf(out, ".set noreorder\n");
    fprintf(out, ".global _start\n");
    fprintf(out, "_start:\n");
    fprintf(out, "    %s $t0, 0($sp)\n", ld_op);      /* argc */
    fprintf(out, "    %s $t1, ess_argc\n", la_op);
    fprintf(out, "    %s $t0, 0($t1)\n", sd_op);
    fprintf(out, "    %s $t0, $sp, %d\n", addi_op, is_64 ? 8 : 4); /* argv */
    fprintf(out, "    %s $t1, ess_argv\n", la_op);
    fprintf(out, "    %s $t0, 0($t1)\n", sd_op);
    fprintf(out, "    jal %s\n", entry_label);
    fprintf(out, "    nop\n");
    fprintf(out, "    move $a0, $v0\n");
    fprintf(out, "    jal ess_exit\n");
    fprintf(out, "    nop\n");
}

void platform_mips32_emit_program_entry(FILE *out, const char *entry_label)
{
    emit_program_entry_bits(out, entry_label, 0);
}

void platform_mips64_emit_program_entry(FILE *out, const char *entry_label)
{
    emit_program_entry_bits(out, entry_label, 1);
}

static void emit_exit_helper(FILE *out, int is_64)
{
    fprintf(out, "ess_exit:\n");
    fprintf(out, "    li $v0, %d\n", is_64 ? NR64_EXIT : NR32_EXIT);
    fprintf(out, "    syscall\n");
    /* Linux exit does not return; keep a guard. */
    fprintf(out, ".Lexit_hang:\n");
    fprintf(out, "    j .Lexit_hang\n");
    fprintf(out, "    nop\n");
}

void platform_mips32_emit_exit_helper(FILE *out)
{
    emit_exit_helper(out, 0);
}

void platform_mips64_emit_exit_helper(FILE *out)
{
    emit_exit_helper(out, 1);
}

/* Emits a Linux MIPS syscall helper. `nr` is the syscall number; `name`
 * is the emitted label; `extra_setup` may set additional argument regs. */
static void emit_sys_helper(FILE *out, const char *label, int nr,
                            int is_64, int negate_error, const char *extra_setup)
{
    const char *sub_op = is_64 ? "dsubu" : "subu";

    fprintf(out, "%s:\n", label);
    if (extra_setup != NULL) {
        fprintf(out, "%s", extra_setup);
    }
    fprintf(out, "    li $v0, %d\n", nr);
    fprintf(out, "    syscall\n");
    if (negate_error) {
        char ok_label[64];
        snprintf(ok_label, sizeof(ok_label), ".L%s_ok", label);
        /* local labels with embedded name are fine */
        fprintf(out, "    beqz $a3, %s\n", ok_label);
        fprintf(out, "    nop\n");
        fprintf(out, "    %s $v0, $zero, $v0\n", sub_op);   /* -errno */
        fprintf(out, "%s:\n", ok_label);
    }
    fprintf(out, "    jr $ra\n");
    fprintf(out, "    nop\n");
}

static void emit_write_helper_bits(FILE *out, int is_64)
{
    emit_sys_helper(out, "ess_sys_write", is_64 ? NR64_WRITE : NR32_WRITE,
                    is_64, 1, NULL);
}

void platform_mips32_emit_write_helper(FILE *out)
{
    emit_write_helper_bits(out, 0);
}

void platform_mips64_emit_write_helper(FILE *out)
{
    emit_write_helper_bits(out, 1);
}

static void emit_io_helpers_bits(FILE *out, int is_64)
{
    int base = is_64 ? NR64_READ : NR32_READ;
    int open_nr = is_64 ? NR64_OPEN : NR32_OPEN;
    int close_nr = is_64 ? NR64_CLOSE : NR32_CLOSE;
    int write_nr = is_64 ? NR64_WRITE : NR32_WRITE;
    (void)write_nr;

    /* read(fd, buf, len) */
    emit_sys_helper(out, "ess_sys_read", base, is_64, 1, NULL);

    /* open(path, flags); mode is fixed to 0644 when O_CREAT is requested. */
    emit_sys_helper(out, "ess_sys_open", open_nr, is_64, 1,
                    "    li $a2, 420\n");   /* mode */

    /* close(fd) */
    emit_sys_helper(out, "ess_sys_close", close_nr, is_64, 1, NULL);
}

void platform_mips32_emit_io_helpers(FILE *out)
{
    emit_io_helpers_bits(out, 0);
}

void platform_mips64_emit_io_helpers(FILE *out)
{
    emit_io_helpers_bits(out, 1);
}

static void emit_unsupported(FILE *out, const char *label)
{
    fprintf(out, "%s:\n", label);
    fprintf(out, "    li $v0, -1\n");
    fprintf(out, "    jr $ra\n");
    fprintf(out, "    nop\n");
}

void platform_mips32_emit_net_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_socket");
    emit_unsupported(out, "ess_sys_bind");
    emit_unsupported(out, "ess_sys_listen");
    emit_unsupported(out, "ess_sys_accept");
    emit_unsupported(out, "ess_sys_setsockopt");
}

void platform_mips64_emit_net_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_socket");
    emit_unsupported(out, "ess_sys_bind");
    emit_unsupported(out, "ess_sys_listen");
    emit_unsupported(out, "ess_sys_accept");
    emit_unsupported(out, "ess_sys_setsockopt");
}

void platform_mips32_emit_process_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_run");
}

void platform_mips64_emit_process_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_run");
}

static void emit_arena_helpers_bits(FILE *out, int is_64)
{
    const char *la_op = is_64 ? "dla" : "la";
    const char *sd_op = is_64 ? "sd" : "sw";
    const char *store_zero = sd_op;

    fprintf(out, ".bss\n");
    fprintf(out, ".align 4\n");
    fprintf(out, "ess_heap: .space %d\n", MIPS_HEAP_BYTES);
    fprintf(out, "ess_heap_used: %s 0\n", is_64 ? ".dword" : ".word");
    fprintf(out, ".text\n");

    fprintf(out, "ess_arena_create:\n");
    fprintf(out, "    %s $t0, ess_heap_used\n", la_op);
    fprintf(out, "    %s $zero, 0($t0)\n", store_zero);   /* reset bump offset */
    fprintf(out, "    %s $v0, ess_heap\n", la_op);
    fprintf(out, "    jr $ra\n");
    fprintf(out, "    nop\n");

    fprintf(out, "ess_arena_destroy:\n");
    fprintf(out, "    %s $t0, ess_heap_used\n", la_op);
    fprintf(out, "    %s $zero, 0($t0)\n", store_zero);
    fprintf(out, "    jr $ra\n");
    fprintf(out, "    nop\n");

    fprintf(out, "ess_arena_overflow:\n");
    /* Reuse ess_exit with failure status. */
    fprintf(out, "    li $a0, 1\n");
    fprintf(out, "    j ess_exit\n");
    fprintf(out, "    nop\n");
}

void platform_mips32_emit_arena_helpers(FILE *out)
{
    emit_arena_helpers_bits(out, 0);
}

void platform_mips64_emit_arena_helpers(FILE *out)
{
    emit_arena_helpers_bits(out, 1);
}

static const char *pick_tool(const char *const *candidates, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        if (ess_tool_available(candidates[i])) {
            return candidates[i];
        }
    }
    return NULL;
}

static int assemble_and_link_mips(const char *asm_path, const char *obj_path,
                                  const char *exe_path, int is_64)
{
    static const char *const mips32_as[] = {
        "mips-linux-gnu-as", "mips-elf-as", "mips-unknown-elf-as"
    };
    static const char *const mips32_ld[] = {
        "mips-linux-gnu-ld", "mips-elf-ld", "mips-unknown-elf-ld"
    };
    static const char *const mips64_as[] = {
        "mips64-linux-gnuabi64-as", "mips64-linux-gnu-as",
        "mips64-elf-as", "mips64-linux-gnuabi64-as"
    };
    static const char *const mips64_ld[] = {
        "mips64-linux-gnuabi64-ld", "mips64-linux-gnu-ld",
        "mips64-elf-ld"
    };
    const char *as;
    const char *ld;
    char *qasm = ess_shell_quote(asm_path);
    char *qobj = ess_shell_quote(obj_path);
    char *qexe = ess_shell_quote(exe_path);
    char command[2048];
    int ok = 0;

    if (qasm == NULL || qobj == NULL || qexe == NULL) {
        fprintf(stderr, "essc: out of memory while preparing the link command\n");
        goto done;
    }

    if (is_64) {
        as = pick_tool(mips64_as, sizeof(mips64_as) / sizeof(mips64_as[0]));
        ld = pick_tool(mips64_ld, sizeof(mips64_ld) / sizeof(mips64_ld[0]));
    } else {
        as = pick_tool(mips32_as, sizeof(mips32_as) / sizeof(mips32_as[0]));
        ld = pick_tool(mips32_ld, sizeof(mips32_ld) / sizeof(mips32_ld[0]));
    }

    /* Fall back to `as`/`ld` when a matching cross-toolchain name is not
     * found; tool-specific failures are reported by the assembler. */
    if (as == NULL) as = "as";
    if (ld == NULL) ld = "ld";

    snprintf(command, sizeof(command),
             "%s -EB %s %s -o %s && %s -EB %s -o %s",
             as, is_64 ? "-march=mips64 -mabi=64" : "-march=mips32 -mabi=32",
             qasm, qobj, ld, qobj, qexe);
    ok = ess_run_command(command);
    if (!ok) {
        fprintf(stderr, "essc: MIPS assembler/linker failed\n");
    }

done:
    free(qasm);
    free(qobj);
    free(qexe);
    return ok;
}

static int platform_mips32_assemble_and_link(const char *asm_path,
                                             const char *obj_path,
                                             const char *exe_path)
{
    return assemble_and_link_mips(asm_path, obj_path, exe_path, 0);
}

static int platform_mips64_assemble_and_link(const char *asm_path,
                                             const char *obj_path,
                                             const char *exe_path)
{
    return assemble_and_link_mips(asm_path, obj_path, exe_path, 1);
}

const EssPlatformOps platform_mips32_ops = {
    platform_mips32_emit_program_entry,
    platform_mips32_emit_exit_helper,
    platform_mips32_emit_write_helper,
    platform_mips32_emit_io_helpers,
    platform_mips32_emit_net_helpers,
    platform_mips32_emit_process_helpers,
    platform_mips32_emit_arena_helpers,
    platform_mips32_assemble_and_link
};

const EssPlatformOps platform_mips64_ops = {
    platform_mips64_emit_program_entry,
    platform_mips64_emit_exit_helper,
    platform_mips64_emit_write_helper,
    platform_mips64_emit_io_helpers,
    platform_mips64_emit_net_helpers,
    platform_mips64_emit_process_helpers,
    platform_mips64_emit_arena_helpers,
    platform_mips64_assemble_and_link
};
