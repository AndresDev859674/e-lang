#include "platform.h"

#include "platform_internal.h"
#include "toolchain.h"

#include <stdio.h>
#include <stdlib.h>

/* Linux PowerPC platform layer for PPC32 / PPC64, big-endian.
 * Syscall number in r0, arguments r3-r8, result r3; `sc` enters the
 * kernel. PowerPC Linux returns -errno in r3 on failure. */

#define PPC_HEAP_BYTES 65536

#define NR_EXIT  1
#define NR_READ  3
#define NR_WRITE 4
#define NR_OPEN  5
#define NR_CLOSE 6

static void emit_load_address(FILE *out, const char *reg, const char *sym)
{
    fprintf(out, "    lis %s, %s@ha\n", reg, sym);
    fprintf(out, "    addi %s, %s, %s@l\n", reg, reg, sym);
}

static void emit_program_entry_bits(FILE *out, const char *entry_label,
                                    int is_64)
{
    const char *ld_op = is_64 ? "ld" : "lwz";
    const char *st_op = is_64 ? "std" : "stw";
    const char *addi_op = "addi";

    fprintf(out, ".data\n");
    fprintf(out, "ess_argc: %s 0\n", is_64 ? ".quad" : ".word");
    fprintf(out, "ess_argv: %s 0\n", is_64 ? ".quad" : ".word");
    fprintf(out, ".text\n");
    fprintf(out, ".global _start\n");
    fprintf(out, "_start:\n");

    /* Capture argc/argv from the initial process stack. */
    emit_load_address(out, "r4", "ess_argc");
    fprintf(out, "    %s r5, 0(r1)\n", ld_op);
    fprintf(out, "    %s r5, 0(r4)\n", st_op);
    emit_load_address(out, "r4", "ess_argv");
    fprintf(out, "    %s r5, r1, %d\n", addi_op, is_64 ? 8 : 4);  /* argv */
    fprintf(out, "    %s r5, 0(r4)\n", st_op);

    fprintf(out, "    bl %s\n", entry_label);
    /* r3 holds main's return value. */
    fprintf(out, "    li r0, %d\n", NR_EXIT);
    fprintf(out, "    sc\n");
    fprintf(out, ".Lstart_exit_hang:\n");
    fprintf(out, "    b .Lstart_exit_hang\n");
}

void platform_ppc32_emit_program_entry(FILE *out, const char *entry_label)
{
    emit_program_entry_bits(out, entry_label, 0);
}

void platform_ppc64_emit_program_entry(FILE *out, const char *entry_label)
{
    emit_program_entry_bits(out, entry_label, 1);
}

static void emit_exit_helper(FILE *out)
{
    fprintf(out, "ess_exit:\n");
    /* r3 already holds the process status. */
    fprintf(out, "    li r0, %d\n", NR_EXIT);
    fprintf(out, "    sc\n");
    fprintf(out, ".Lexit_exit_hang:\n");
    fprintf(out, "    b .Lexit_exit_hang\n");
}

void platform_ppc32_emit_exit_helper(FILE *out) { emit_exit_helper(out); }
void platform_ppc64_emit_exit_helper(FILE *out) { emit_exit_helper(out); }

static void emit_sys_helper(FILE *out, const char *label, int nr,
                            const char *extra_setup)
{
    fprintf(out, "%s:\n", label);
    if (extra_setup != NULL) {
        fprintf(out, "%s", extra_setup);
    }
    fprintf(out, "    li r0, %d\n", nr);
    fprintf(out, "    sc\n");
    fprintf(out, "    blr\n");
}

static void emit_write_helper(FILE *out)
{
    emit_sys_helper(out, "ess_sys_write", NR_WRITE, NULL);
}

void platform_ppc32_emit_write_helper(FILE *out) { emit_write_helper(out); }
void platform_ppc64_emit_write_helper(FILE *out) { emit_write_helper(out); }

static void emit_io_helpers(FILE *out)
{
    /* read(fd, buf, len) */
    emit_sys_helper(out, "ess_sys_read", NR_READ, NULL);
    /* open(path, flags); mode is fixed to 0644 when O_CREAT is requested. */
    emit_sys_helper(out, "ess_sys_open", NR_OPEN, "    li r5, 420\n");
    /* close(fd) */
    emit_sys_helper(out, "ess_sys_close", NR_CLOSE, NULL);
}

void platform_ppc32_emit_io_helpers(FILE *out) { emit_io_helpers(out); }
void platform_ppc64_emit_io_helpers(FILE *out) { emit_io_helpers(out); }

static void emit_unsupported(FILE *out, const char *label)
{
    fprintf(out, "%s:\n", label);
    fprintf(out, "    li r3, -1\n");
    fprintf(out, "    blr\n");
}

void platform_ppc32_emit_net_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_socket");
    emit_unsupported(out, "ess_sys_bind");
    emit_unsupported(out, "ess_sys_listen");
    emit_unsupported(out, "ess_sys_accept");
    emit_unsupported(out, "ess_sys_setsockopt");
}

void platform_ppc64_emit_net_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_socket");
    emit_unsupported(out, "ess_sys_bind");
    emit_unsupported(out, "ess_sys_listen");
    emit_unsupported(out, "ess_sys_accept");
    emit_unsupported(out, "ess_sys_setsockopt");
}

void platform_ppc32_emit_process_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_run");
}

void platform_ppc64_emit_process_helpers(FILE *out)
{
    emit_unsupported(out, "ess_sys_run");
}

static void emit_arena_helpers(FILE *out, int is_64)
{
    const char *ld_op = is_64 ? "ld" : "lwz";
    const char *st_op = is_64 ? "std" : "stw";
    (void)ld_op;

    fprintf(out, ".bss\n");
    fprintf(out, ".align 4\n");
    fprintf(out, "ess_heap: .space %d\n", PPC_HEAP_BYTES);
    fprintf(out, "ess_heap_used: %s 0\n", is_64 ? ".quad" : ".word");
    fprintf(out, ".text\n");

    fprintf(out, "ess_arena_create:\n");
    emit_load_address(out, "r4", "ess_heap_used");
    fprintf(out, "    li r5, 0\n");
    fprintf(out, "    %s r5, 0(r4)\n", st_op);    /* reset bump offset */
    emit_load_address(out, "r3", "ess_heap");
    fprintf(out, "    blr\n");

    fprintf(out, "ess_arena_destroy:\n");
    emit_load_address(out, "r4", "ess_heap_used");
    fprintf(out, "    li r5, 0\n");
    fprintf(out, "    %s r5, 0(r4)\n", st_op);
    fprintf(out, "    blr\n");

    fprintf(out, "ess_arena_overflow:\n");
    fprintf(out, "    li r3, 1\n");
    fprintf(out, "    b ess_exit\n");
}

void platform_ppc32_emit_arena_helpers(FILE *out) { emit_arena_helpers(out, 0); }
void platform_ppc64_emit_arena_helpers(FILE *out) { emit_arena_helpers(out, 1); }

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

static int assemble_and_link_ppc(const char *asm_path, const char *obj_path,
                                 const char *exe_path, int is_64)
{
    static const char *const ppc32_as[] = {
        "powerpc-linux-gnu-as", "powerpc-unknown-linux-gnu-as",
        "ppc-linux-gnu-as", "powerpc-elf-as"
    };
    static const char *const ppc32_ld[] = {
        "powerpc-linux-gnu-ld", "powerpc-unknown-linux-gnu-ld",
        "ppc-linux-gnu-ld", "powerpc-elf-ld"
    };
    static const char *const ppc64_as[] = {
        "powerpc64-linux-gnu-as", "powerpc64-unknown-linux-gnu-as",
        "ppc64-linux-gnu-as", "powerpc64-elf-as"
    };
    static const char *const ppc64_ld[] = {
        "powerpc64-linux-gnu-ld", "powerpc64-unknown-linux-gnu-ld",
        "ppc64-linux-gnu-ld", "powerpc64-elf-ld"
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
        as = pick_tool(ppc64_as, sizeof(ppc64_as) / sizeof(ppc64_as[0]));
        ld = pick_tool(ppc64_ld, sizeof(ppc64_ld) / sizeof(ppc64_ld[0]));
    } else {
        as = pick_tool(ppc32_as, sizeof(ppc32_as) / sizeof(ppc32_as[0]));
        ld = pick_tool(ppc32_ld, sizeof(ppc32_ld) / sizeof(ppc32_ld[0]));
    }

    if (as == NULL) as = "as";
    if (ld == NULL) ld = "ld";

    snprintf(command, sizeof(command),
             "%s -mregnames %s -o %s && %s %s -o %s",
             as, qasm, qobj, ld, qobj, qexe);
    ok = ess_run_command(command);
    if (!ok) {
        fprintf(stderr, "essc: PowerPC assembler/linker failed\n");
    }

done:
    free(qasm);
    free(qobj);
    free(qexe);
    return ok;
}

static int platform_ppc32_assemble_and_link(const char *asm_path,
                                            const char *obj_path,
                                            const char *exe_path)
{
    return assemble_and_link_ppc(asm_path, obj_path, exe_path, 0);
}

static int platform_ppc64_assemble_and_link(const char *asm_path,
                                            const char *obj_path,
                                            const char *exe_path)
{
    return assemble_and_link_ppc(asm_path, obj_path, exe_path, 1);
}

const EssPlatformOps platform_ppc32_ops = {
    platform_ppc32_emit_program_entry,
    platform_ppc32_emit_exit_helper,
    platform_ppc32_emit_write_helper,
    platform_ppc32_emit_io_helpers,
    platform_ppc32_emit_net_helpers,
    platform_ppc32_emit_process_helpers,
    platform_ppc32_emit_arena_helpers,
    platform_ppc32_assemble_and_link
};

const EssPlatformOps platform_ppc64_ops = {
    platform_ppc64_emit_program_entry,
    platform_ppc64_emit_exit_helper,
    platform_ppc64_emit_write_helper,
    platform_ppc64_emit_io_helpers,
    platform_ppc64_emit_net_helpers,
    platform_ppc64_emit_process_helpers,
    platform_ppc64_emit_arena_helpers,
    platform_ppc64_assemble_and_link
};
