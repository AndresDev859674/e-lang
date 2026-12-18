#include "target.h"

#include "codegen_arm32.h"
#include "codegen_mips.h"
#include "codegen_ppc.h"
#include "codegen_riscv64.h"
#include "codegen_x86_16.h"
#include "codegen_x86_32.h"
#include "codegen_x86_64.h"

#include <string.h>

static const char *const x86_64_regs[] = {
    "rax", "rbx", "rcx", "rdx", "rsi", "rdi",
    "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"
};

static const char *const x86_32_regs[] = {
    "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp"
};

static const char *const x86_16_regs[] = {
    "ax", "bx", "cx", "dx", "si", "di", "bp"
};

static const char *const arm32_regs[] = {
    "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7",
    "r8", "r9", "r10", "r11", "r12", "fp", "lr"
};

static const char *const riscv64_regs[] = {
    "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7",
    "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7",
    "s8", "s9", "s10", "s11", "t0", "t1", "t2", "t3",
    "t4", "t5", "t6", "x5", "x6", "x7", "x28", "x29", "x30", "x31"
};

static const char *const mips_regs[] = {
    "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3",
    "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
    "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7",
    "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra", "s8"
};

static const char *const ppc_regs[] = {
    "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8",
    "r9", "r10", "r11", "r12", "r13", "r14", "r15", "r16",
    "r17", "r18", "r19", "r20", "r21", "r22", "r23", "r24",
    "r25", "r26", "r27", "r28", "r29", "r30", "r31", "lr"
};

static const EssTarget targets[] = {
    {
        ESS_TARGET_X86_64_LINUX, "x86_64-linux",
        "x86-64 Linux ELF (nasm -f elf64 + ld)",
        8, 1, 1, x86_64_regs,
        sizeof(x86_64_regs) / sizeof(x86_64_regs[0]), codegen_x86_64
    },
    {
        ESS_TARGET_X86_64_FREESTANDING, "x86_64-freestanding",
        "x86-64 bare-metal ELF with a static .bss arena",
        8, 1, 1, x86_64_regs,
        sizeof(x86_64_regs) / sizeof(x86_64_regs[0]), codegen_x86_64
    },
    {
        ESS_TARGET_X86_32, "x86_32",
        "x86-32 Linux ELF (nasm -f elf32 + ld -m elf_i386)",
        4, 1, 1, x86_32_regs,
        sizeof(x86_32_regs) / sizeof(x86_32_regs[0]), codegen_x86_32
    },
    {
        ESS_TARGET_X86_16, "x86_16",
        "16-bit real-mode flat binary (.COM or boot sector)",
        2, 1, 1, x86_16_regs,
        sizeof(x86_16_regs) / sizeof(x86_16_regs[0]), codegen_x86_16
    },
    {
        ESS_TARGET_ARM32, "arm32",
        "ARMv7 bare metal (GAS + arm-none-eabi-ld)",
        4, 1, 0, arm32_regs,
        sizeof(arm32_regs) / sizeof(arm32_regs[0]), codegen_arm32
    },
    {
        ESS_TARGET_RISCV64, "riscv64",
        "RISC-V 64 bare metal (GAS + riscv64-elf-ld)",
        8, 1, 0, riscv64_regs,
        sizeof(riscv64_regs) / sizeof(riscv64_regs[0]), codegen_riscv64
    },
    {
        ESS_TARGET_WIN32, "win32",
        "Windows 32-bit PE executable (nasm -f win32 + ld, kernel32)",
        4, 1, 1, x86_32_regs,
        sizeof(x86_32_regs) / sizeof(x86_32_regs[0]), codegen_x86_32
    },
    {
        ESS_TARGET_WIN64, "win64",
        "Windows 64-bit PE executable (nasm -f win64 + ld, kernel32; Microsoft x64 ABI)",
        8, 1, 1, x86_64_regs,
        sizeof(x86_64_regs) / sizeof(x86_64_regs[0]), codegen_x86_64
    },
    {
        ESS_TARGET_MIPS32, "mips32",
        "MIPS32 big-endian Linux (GAS + mips-linux-gnu-ld)",
        4, 0, 0, mips_regs,
        sizeof(mips_regs) / sizeof(mips_regs[0]), codegen_mips32
    },
    {
        ESS_TARGET_MIPS64, "mips64",
        "MIPS64 big-endian Linux (GAS + mips64-linux-gnuabi64-ld)",
        8, 0, 0, mips_regs,
        sizeof(mips_regs) / sizeof(mips_regs[0]), codegen_mips64
    },
    {
        ESS_TARGET_PPC32, "ppc32",
        "PowerPC 32-bit big-endian Linux (GAS + powerpc-linux-gnu-ld)",
        4, 0, 0, ppc_regs,
        sizeof(ppc_regs) / sizeof(ppc_regs[0]), codegen_ppc32
    },
    {
        ESS_TARGET_PPC64, "ppc64",
        "PowerPC 64-bit big-endian Linux (GAS + powerpc64-linux-gnu-ld)",
        8, 0, 0, ppc_regs,
        sizeof(ppc_regs) / sizeof(ppc_regs[0]), codegen_ppc64
    }
};

const EssTarget *target_default(void)
{
    return &targets[0];
}

const EssTarget *target_lookup(const char *name)
{
    size_t i;

    if (name == NULL) {
        return NULL;
    }
    for (i = 0; i < sizeof(targets) / sizeof(targets[0]); ++i) {
        if (strcmp(name, targets[i].name) == 0) {
            return &targets[i];
        }
    }
    return NULL;
}

int target_valid_register(const EssTarget *target, const char *name)
{
    size_t i;

    if (target == NULL || name == NULL) {
        return 0;
    }
    for (i = 0; i < target->register_count; ++i) {
        if (strcmp(name, target->registers[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

int target_slot_bytes(const EssTarget *target)
{
    if (target == NULL) {
        return 8;
    }
    switch (target->id) {
    case ESS_TARGET_X86_16:
        return 2;
    case ESS_TARGET_X86_32:
    case ESS_TARGET_WIN32:
    case ESS_TARGET_MIPS32:
    case ESS_TARGET_PPC32:
        return 4;
    default:
        return 8;
    }
}

int target_supports_no_nasm(const EssTarget *target)
{
    if (target == NULL) {
        return 0;
    }
    return target->id == ESS_TARGET_X86_64_LINUX ||
           target->id == ESS_TARGET_WIN64;
}
