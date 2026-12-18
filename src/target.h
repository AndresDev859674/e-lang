#ifndef ESS_TARGET_H
#define ESS_TARGET_H

#include "ast.h"

#include <stddef.h>
#include <stdio.h>

typedef enum {
    ESS_TARGET_X86_64_LINUX = 0,
    ESS_TARGET_X86_64_FREESTANDING,
    ESS_TARGET_X86_32,
    ESS_TARGET_X86_16,
    ESS_TARGET_ARM32,
    ESS_TARGET_RISCV64,
    ESS_TARGET_WIN32,
    ESS_TARGET_WIN64,
    ESS_TARGET_MIPS32,
    ESS_TARGET_MIPS64,
    ESS_TARGET_PPC32,
    ESS_TARGET_PPC64
} EssTargetId;

typedef struct {
    EssTargetId id;
    const char *name;
    const char *summary;
    int pointer_bytes;
    int little_endian;
    int nasm_syntax;            /* 1: NASM, 0: GNU as */
    const char *const *registers;
    size_t register_count;
    int (*codegen)(FILE *out, const Program *program, char *err, size_t err_size);
} EssTarget;

const EssTarget *target_default(void);
const EssTarget *target_lookup(const char *name);
int target_valid_register(const EssTarget *target, const char *name);
/* Bytes per analyzer stack slot for a target's code generator. */
int target_slot_bytes(const EssTarget *target);
/* Whether the target has a direct machine-code emitter (-nn). */
int target_supports_no_nasm(const EssTarget *target);

#endif /* ESS_TARGET_H */
