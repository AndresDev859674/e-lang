#include "codegen_x86_64.h"

#include "common.h"
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned long label_counter = 0;
static int ms_abi = 0;          /* Microsoft x64 calling convention (win64) */

#define MAX_SESSION_NESTING 64

typedef struct {
    size_t base_slot;
    size_t used_slot;
    long long capacity;
} SessionFrame;

static SessionFrame session_frames[MAX_SESSION_NESTING];
static int session_runtime_depth = 0;

/* The native x86-64 backend always writes memory in host (little-endian)
 * order internally; values declared with the opposite byte order are swapped
 * at the storage boundary with a single hardware instruction. */
static int endian_needs_swap(int endian, int width)
{
    return endian == ENDIAN_BIG && width > 8; /* host is little-endian */
}

static int width_bytes(int width)
{
    if (width <= 8) return 1;
    if (width <= 16) return 2;
    if (width <= 32) return 4;
    return 8;
}

static const char *reg_of_size(const char *reg, int bytes)
{
    static const char *q[] = {
        "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp",
        "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"
    };
    static const char *d[] = {
        "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp", "esp",
        "r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"
    };
    static const char *w[] = {
        "ax", "bx", "cx", "dx", "si", "di", "bp", "sp",
        "r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w"
    };
    static const char *b[] = {
        "al", "bl", "cl", "dl", "sil", "dil", "bpl", "spl",
        "r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"
    };
    size_t i;

    for (i = 0; i < sizeof(q) / sizeof(q[0]); ++i) {
        if (strcmp(reg, q[i]) == 0) {
            if (bytes == 1) return b[i];
            if (bytes == 2) return w[i];
            if (bytes == 4) return d[i];
            return q[i];
        }
    }
    return reg;
}

static void emit_byte_swap(FILE *out, const char *reg, int bytes)
{
    if (bytes == 2) {
        fprintf(out, "    rol %s, 8\n", reg_of_size(reg, 2));
    } else if (bytes == 4) {
        fprintf(out, "    bswap %s\n", reg_of_size(reg, 4));
    } else if (bytes >= 8) {
        fprintf(out, "    bswap %s\n", reg_of_size(reg, 8));
    }
}

/* Stack frame (after "push rbp"):
 *   [rbp-8], [rbp-16], ... are compiler-assigned slots.
 * Each scope allocates its own slots with "sub rsp, N" (N a multiple of 16)
 * and releases them with "add rsp, N" just before its closing brace.
 * Arena scopes additionally inject munmap and zero the arena slots.
 * Register-bound variables live in their physical register and use no slot. */

static size_t slot_offset(size_t slot)
{
    return 8 * (slot + 1);
}

/* Session arena context shared by @high runtime helpers:
 * rdx = base address, rcx = address of used-byte slot, r8 = capacity. */
static void emit_arena_ctx(FILE *out, size_t base_slot, size_t used_slot,
                           long long capacity)
{
    fprintf(out, "    mov rdx, [rbp-%zu]\n", slot_offset(base_slot));
    fprintf(out, "    lea rcx, [rbp-%zu]\n", slot_offset(used_slot));
    fprintf(out, "    mov r8, %lld\n", capacity);
}

static void emit_session_destroy(FILE *out, size_t base_slot,
                                 long long capacity)
{
    if (ms_abi) {
        fprintf(out, "    mov rcx, [rbp-%zu]\n", slot_offset(base_slot));
        fprintf(out, "    mov rdx, %lld\n", capacity);
        fprintf(out, "    sub rsp, 32\n");
        fprintf(out, "    call ess_arena_destroy\n");
        fprintf(out, "    add rsp, 32\n");
    } else {
        fprintf(out, "    mov rdi, [rbp-%zu]\n", slot_offset(base_slot));
        fprintf(out, "    mov rsi, %lld\n", capacity);
        fprintf(out, "    call ess_arena_destroy\n");
    }
}

/* Release every session opened inside the current function on an early ret. */
static void emit_session_cleanup_all(FILE *out)
{
    int i;
    if (session_runtime_depth == 0) {
        return;
    }
    fprintf(out, "    push rax\n"); /* preserve return value */
    for (i = session_runtime_depth - 1; i >= 0; --i) {
        emit_session_destroy(out, session_frames[i].base_slot,
                             session_frames[i].capacity);
    }
    fprintf(out, "    pop rax\n");
}

static void emit_expr(FILE *out, const Expr *expr, const char *reg);
static void emit_str_operand(FILE *out, const Expr *expr);

static int expr_is_aggregate(const Expr *expr)
{
    return expr->array_count > 0 || expr->type == TYPE_STRUCT;
}

/* Computes the byte address of an aggregate lvalue (local struct/array,
 * indexed element, or struct field) into r11, then copies it to dest. */
static void emit_aggregate_addr(FILE *out, const Expr *expr, const char *dest)
{
    if (expr->kind == EXPR_IDENT) {
        if (expr->reg_name != NULL) {
            fprintf(out, "    mov r11, %s\n", expr->reg_name);
        } else {
            fprintf(out, "    lea r11, [rbp-%zu]\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
        }
    } else if (expr->kind == EXPR_INDEX) {
        if (expr->reg_name != NULL) {
            fprintf(out, "    mov r11, %s\n", expr->reg_name);
        } else if (expr->base_is_array) {
            fprintf(out, "    lea r11, [rbp-%zu]\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
        } else {
            fprintf(out, "    mov r11, [rbp-%zu]\n", slot_offset(expr->slot));
        }
        fprintf(out, "    push r11\n");
        emit_expr(out, expr->sub, "rdx");
        if (expr->stride > 1) {
            fprintf(out, "    imul rdx, %zu\n", expr->stride);
        }
        fprintf(out, "    pop r11\n");
        fprintf(out, "    add r11, rdx\n");
    } else if (expr->kind == EXPR_FIELD) {
        if (expr->sub != NULL) {
            if (expr->reg_name != NULL) {
                fprintf(out, "    mov r11, %s\n", expr->reg_name);
            } else if (expr->base_is_array) {
                fprintf(out, "    lea r11, [rbp-%zu]\n",
                        slot_offset(expr->slot + expr->block_slots - 1));
            } else {
                fprintf(out, "    mov r11, [rbp-%zu]\n", slot_offset(expr->slot));
            }
            fprintf(out, "    push r11\n");
            emit_expr(out, expr->sub, "rdx");
            if (expr->stride > 1) {
                fprintf(out, "    imul rdx, %zu\n", expr->stride);
            }
            fprintf(out, "    pop r11\n");
            fprintf(out, "    add r11, rdx\n");
        } else if (expr->base_is_ptr) {
            if (expr->reg_name != NULL) {
                fprintf(out, "    mov r11, %s\n", expr->reg_name);
            } else {
                fprintf(out, "    mov r11, [rbp-%zu]\n", slot_offset(expr->slot));
            }
        } else {
            fprintf(out, "    lea r11, [rbp-%zu]\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
        }
        if (expr->field_offset > 0) {
            fprintf(out, "    add r11, %zu\n", expr->field_offset);
        }
    }
    if (strcmp(dest, "r11") != 0) {
        fprintf(out, "    mov %s, r11\n", dest);
    }
}

static void emit_load_addr(FILE *out, const char *reg, int bytes,
                           int endian, int width)
{
    const char *dst = strcmp(reg, "r11") == 0 ? "rax" : reg;

    if (bytes == 1) {
        fprintf(out, "    movzx %s, byte [r11]\n", dst);
    } else if (bytes == 2) {
        fprintf(out, "    movzx %s, word [r11]\n", dst);
    } else if (bytes == 4) {
        fprintf(out, "    mov %s, dword [r11]\n", reg_of_size(dst, 4));
    } else {
        fprintf(out, "    mov %s, qword [r11]\n", dst);
    }
    if (endian_needs_swap(endian, width)) {
        emit_byte_swap(out, dst, bytes);
    }
    if (strcmp(dst, reg) != 0) {
        fprintf(out, "    mov %s, %s\n", reg, dst);
    }
}

static void emit_store_rax(FILE *out, int bytes, int endian, int width)
{
    if (endian_needs_swap(endian, width)) {
        emit_byte_swap(out, "rax", bytes);
    }
    if (bytes == 1) {
        fprintf(out, "    mov [r11], al\n");
    } else if (bytes == 2) {
        fprintf(out, "    mov [r11], ax\n");
    } else if (bytes == 4) {
        fprintf(out, "    mov [r11], eax\n");
    } else {
        fprintf(out, "    mov [r11], rax\n");
    }
}

/* E//-to-E// call sequence for user-defined functions. Arguments are evaluated
 * left to right into a 16-byte-aligned outgoing area and the first six are
 * loaded into the System V integer argument registers; any further arguments
 * stay on the stack where the callee reads them above its frame. */
static void emit_user_call(FILE *out, const char *name, Expr *const *args,
                           size_t arg_count)
{
    static const char *const sysv_regs[6] = {
        "rdi", "rsi", "rdx", "rcx", "r8", "r9"
    };
    static const char *const ms_regs[4] = { "rcx", "rdx", "r8", "r9" };
    size_t frame;
    size_t i;

    if (ms_abi) {
        size_t need = arg_count > 4
            ? 32 + (arg_count - 4) * 8   /* shadow space + stack arguments */
            : arg_count * 8;            /* temporaries only */
        frame = ((need + 15) / 16) * 16;
        if (frame > 0) {
            fprintf(out, "    sub rsp, %zu\n", frame);
        }
        for (i = 0; i < arg_count; ++i) {
            emit_expr(out, args[i], "rax");
            fprintf(out, "    mov [rsp + %zu], rax\n", i * 8);
        }
        for (i = 0; i < arg_count && i < 4; ++i) {
            fprintf(out, "    mov %s, [rsp + %zu]\n", ms_regs[i], i * 8);
        }
        fprintf(out, "    call %s\n", name);
        if (frame > 0) {
            fprintf(out, "    add rsp, %zu\n", frame);
        }
        return;
    }

    frame = ((arg_count * 8 + 15) / 16) * 16;
    if (frame > 0) {
        fprintf(out, "    sub rsp, %zu\n", frame);
    }
    for (i = 0; i < arg_count; ++i) {
        emit_expr(out, args[i], "rax");
        fprintf(out, "    mov [rsp + %zu], rax\n", i * 8);
    }
    for (i = 0; i < arg_count && i < 6; ++i) {
        fprintf(out, "    mov %s, [rsp + %zu]\n", sysv_regs[i], i * 8);
    }
    for (i = 6; i < arg_count; ++i) {
        fprintf(out, "    mov rax, [rsp + %zu]\n", i * 8);
        fprintf(out, "    mov [rsp + %zu], rax\n", (i - 6) * 8);
    }
    fprintf(out, "    call %s\n", name);
    if (frame > 0) {
        fprintf(out, "    add rsp, %zu\n", frame);
    }
}

/* Microsoft x64 call sequence: 32-byte shadow space, stack args above it,
 * 16-byte alignment, RCX/RDX/R8/R9 for the first four integer arguments.
 * All argument values are evaluated in order into a reserved call frame. */
static void emit_ms_call(FILE *out, Expr *const *args, size_t arg_count,
                         const char *helper)
{
    static const char *const regs[4] = { "rcx", "rdx", "r8", "r9" };
    size_t extra = arg_count > 4 ? arg_count - 4 : 0;
    size_t frame_size = 32 + extra * 8;
    size_t i;

    frame_size = (frame_size + 15) & ~(size_t)15;

    fprintf(out, "    sub rsp, %zu\n", frame_size);
    for (i = 0; i < arg_count; ++i) {
        size_t offset;
        emit_expr(out, args[i], "rax");
        if (i < 4) {
            offset = i * 8;             /* temporaries in shadow space */
        } else {
            offset = 32 + (i - 4) * 8;  /* stack args above shadow */
        }
        fprintf(out, "    mov [rsp + %zu], rax\n", offset);
    }
    for (i = 0; i < arg_count && i < 4; ++i) {
        fprintf(out, "    mov %s, [rsp + %zu]\n", regs[i], i * 8);
    }
    fprintf(out, "    call %s\n", helper);
    fprintf(out, "    add rsp, %zu\n", frame_size);
}

void codegen_x86_64_set_ms_abi(int enable)
{
    ms_abi = enable ? 1 : 0;
}

/* Load an indexed base into reg. A register-bound base is pushed first so that
 * evaluating the index cannot clobber it. */

static void emit_expr(FILE *out, const Expr *expr, const char *reg)
{
    switch (expr->kind) {
    case EXPR_INT:
        fprintf(out, "    mov %s, %lld\n", reg, expr->int_value);
        break;

    case EXPR_STRING:
        fprintf(out, "    lea %s, [rel str_%zu]\n", reg, expr->string_index);
        break;

    case EXPR_IDENT:
        if (expr_is_aggregate(expr)) {
            emit_aggregate_addr(out, expr, reg);
            break;
        }
        if (expr->reg_name != NULL) {
            if (strcmp(reg, expr->reg_name) != 0) {
                fprintf(out, "    mov %s, %s\n", reg, expr->reg_name);
            }
        } else {
            fprintf(out, "    mov %s, [rbp-%zu]\n", reg, slot_offset(expr->slot));
        }
        if (expr->type != TYPE_PTR && endian_needs_swap(expr->endian, expr->width)) {
            emit_byte_swap(out, reg, width_bytes(expr->width));
        }
        break;

    case EXPR_MOVE:
        if (expr->reg_name != NULL) {
            if (strcmp(reg, expr->reg_name) != 0) {
                fprintf(out, "    mov %s, %s\n", reg, expr->reg_name);
            }
        } else {
            fprintf(out, "    mov %s, [rbp-%zu]\n", reg, slot_offset(expr->slot));
        }
        if (expr->type != TYPE_PTR && endian_needs_swap(expr->endian, expr->width)) {
            emit_byte_swap(out, reg, width_bytes(expr->width));
        }
        break;

    case EXPR_INDEX:
        if (expr->base_is_vec) {
            /* vec<T> indexing scales by element size; data pointer lives
             * in word 0 of the session-allocated vector header. */
            emit_expr(out, expr->sub, "rdx"); /* element index */
            fprintf(out, "    mov r11, [rbp-%zu]\n", slot_offset(expr->slot));
            fprintf(out, "    mov r11, [r11]\n");      /* data pointer */
            if (expr->elem_size > 1) {
                fprintf(out, "    imul rdx, %d\n", expr->elem_size);
            }
            fprintf(out, "    add r11, rdx\n");
            if (expr->elem_size == 2) {
                fprintf(out, "    movzx %s, word [r11]\n", reg);
            } else if (expr->elem_size == 4) {
                fprintf(out, "    mov %s, dword [r11]\n", reg_of_size(reg, 4));
            } else if (expr->elem_size == 8) {
                fprintf(out, "    mov %s, qword [r11]\n", reg);
            } else {
                fprintf(out, "    movzx %s, byte [r11]\n", reg);
            }
            break;
        }
        emit_aggregate_addr(out, expr, "r11");
        if (expr->type == TYPE_STRUCT) {
            if (strcmp(reg, "r11") != 0) {
                fprintf(out, "    mov %s, r11\n", reg);
            }
        } else {
            emit_load_addr(out, reg, expr->elem_size, expr->endian,
                           expr->elem_size * 8);
        }
        break;

    case EXPR_ALLOC:
        emit_expr(out, expr->sub, "rdx");                  /* requested size */
        fprintf(out, "    test rdx, rdx\n");
        fprintf(out, "    js ess_arena_overflow\n");       /* negative size */
        fprintf(out, "    mov rcx, [rbp-%zu]\n", slot_offset(expr->used_slot));
        fprintf(out, "    mov rax, %lld\n", expr->capacity);
        fprintf(out, "    sub rax, rcx\n");                /* used > capacity? */
        fprintf(out, "    jc ess_arena_overflow\n");
        fprintf(out, "    cmp rdx, rax\n");
        fprintf(out, "    ja ess_arena_overflow\n");       /* size > remaining */
        fprintf(out, "    mov rax, [rbp-%zu]\n", slot_offset(expr->base_slot));
        fprintf(out, "    add rax, rcx\n");                /* base + old used */
        fprintf(out, "    add rcx, rdx\n");                /* new used offset */
        fprintf(out, "    mov [rbp-%zu], rcx\n", slot_offset(expr->used_slot));
        if (strcmp(reg, "rax") != 0) {
            fprintf(out, "    mov %s, rax\n", reg);
        }
        break;

    case EXPR_BINARY:
        if (expr->op == BINOP_ADD && expr->str_concat) {
            /* String concatenation allocates a new header + byte buffer in
             * the enclosing session arena. */
            emit_str_operand(out, expr->sub);              /* left str */
            fprintf(out, "    push rax\n");
            emit_str_operand(out, expr->right);            /* right str */
            fprintf(out, "    mov rsi, rax\n");
            fprintf(out, "    pop rdi\n");
            emit_arena_ctx(out, expr->base_slot, expr->used_slot,
                           expr->capacity);
            fprintf(out, "    call ess_str_concat\n");
            if (strcmp(reg, "rax") != 0) {
                fprintf(out, "    mov %s, rax\n", reg);
            }
            break;
        }
        emit_expr(out, expr->sub, "rax");                  /* left */
        fprintf(out, "    push rax\n");
        emit_expr(out, expr->right, "rax");                /* right */
        fprintf(out, "    mov r11, rax\n");
        fprintf(out, "    pop rax\n");
        if (expr->op == BINOP_ADD) {
            fprintf(out, "    add rax, r11\n");
        } else if (expr->op == BINOP_SUB) {
            fprintf(out, "    sub rax, r11\n");
        } else if (expr->op == BINOP_MUL) {
            fprintf(out, "    imul rax, r11\n");
        } else if (expr->op == BINOP_DIV || expr->op == BINOP_MOD) {
            fprintf(out, "    xor edx, edx\n");
            fprintf(out, "    div r11\n");
            if (expr->op == BINOP_MOD) {
                fprintf(out, "    mov rax, rdx\n");
            }
        } else if (expr->op == BINOP_SHL || expr->op == BINOP_SHR) {
            fprintf(out, "    mov rcx, r11\n");
            fprintf(out, "    %s rax, cl\n",
                    expr->op == BINOP_SHL ? "shl" : "shr");
        } else if (expr->op == BINOP_AND) {
            fprintf(out, "    and rax, r11\n");
        } else if (expr->op == BINOP_OR) {
            fprintf(out, "    or rax, r11\n");
        } else if (expr->op == BINOP_XOR) {
            fprintf(out, "    xor rax, r11\n");
        } else {
            const char *set = NULL;
            switch (expr->op) {
            case BINOP_EQ: set = "sete"; break;
            case BINOP_NE: set = "setne"; break;
            case BINOP_LT: set = "setl"; break;
            case BINOP_LE: set = "setle"; break;
            case BINOP_GT: set = "setg"; break;
            case BINOP_GE: set = "setge"; break;
            default: break;
            }
            fprintf(out, "    cmp rax, r11\n");
            fprintf(out, "    %s al\n", set != NULL ? set : "sete");
            fprintf(out, "    movzx rax, al\n");
        }
        if (strcmp(reg, "rax") != 0) {
            fprintf(out, "    mov %s, rax\n", reg);
        }
        break;

    case EXPR_UNARY:
        emit_expr(out, expr->sub, "rax");
        if (expr->op == UNOP_NEG) {
            fprintf(out, "    neg rax\n");
        } else if (expr->op == UNOP_NOT) {
            fprintf(out, "    test rax, rax\n");
            fprintf(out, "    sete al\n");
            fprintf(out, "    movzx rax, al\n");
        } else {
            fprintf(out, "    not rax\n");
        }
        if (strcmp(reg, "rax") != 0) {
            fprintf(out, "    mov %s, rax\n", reg);
        }
        break;

    case EXPR_CALL:
        emit_user_call(out, expr->name, expr->args, expr->arg_count);
        if (strcmp(reg, "rax") != 0) {
            fprintf(out, "    mov %s, rax\n", reg);
        }
        break;

    case EXPR_BITPACK: {
        const BitStruct *layout = expr->layout;
        size_t value_index = 0;
        size_t cursor = 0; /* bits consumed from the low (little) or high end */
        size_t i;
        int big = expr->endian == ENDIAN_BIG;

        fprintf(out, "    mov rax, 0\n");
        if (layout == NULL) {
            break;
        }
        for (i = 0; i < layout->field_count; ++i) {
            const BitField *field = &layout->fields[i];
            size_t shift;
            if (field->is_pad) {
                cursor += (size_t)field->width; /* zero-filled padding */
                continue;
            }
            if (value_index >= expr->item_count) {
                break;
            }
            shift = big
                ? (size_t)layout->total_bits - cursor - (size_t)field->width
                : cursor;
            fprintf(out, "    push rax\n");
            emit_expr(out, expr->items[value_index], "r11");
            if (field->width < 64) {
                fprintf(out, "    mov rdx, 0x%llX\n",
                        (unsigned long long)((1ULL << field->width) - 1ULL));
                fprintf(out, "    and r11, rdx\n");
            }
            if (shift > 0) {
                fprintf(out, "    shl r11, %zu\n", shift);
            }
            fprintf(out, "    pop rax\n");
            fprintf(out, "    or rax, r11\n");
            cursor += (size_t)field->width;
            ++value_index;
        }
        if (strcmp(reg, "rax") != 0) {
            fprintf(out, "    mov %s, rax\n", reg);
        }
        break;
    }

    case EXPR_FIELD:
        if (expr->field_is_meta) {
            fprintf(out, "    mov rax, [rbp-%zu]\n", slot_offset(expr->slot));
            if (strcmp(expr->field, "ptr") == 0) {
                /* str.ptr: byte pointer at offset 0 in the session header. */
                fprintf(out, "    mov rax, [rax]\n");
            } else if (strcmp(expr->field, "len") == 0) {
                /* str.len / vec.len share the length word at offset 8. */
                fprintf(out, "    mov rax, [rax + 8]\n");
            }
            if (strcmp(reg, "rax") != 0) {
                fprintf(out, "    mov %s, rax\n", reg);
            }
            break;
        }
        emit_aggregate_addr(out, expr, "r11");
        if (expr->type == TYPE_STRUCT || expr->array_count > 0) {
            if (strcmp(reg, "r11") != 0) {
                fprintf(out, "    mov %s, r11\n", reg);
            }
        } else {
            emit_load_addr(out, reg, (int)expr->elem_size, expr->endian,
                           expr->width);
        }
        break;

    case EXPR_STRUCT_LIT:
    case EXPR_ARRAY_LIT:
        /* Aggregate literals are flattened into STMT_LET initializers. */
        break;

    case EXPR_SIZEOF:
        fprintf(out, "    mov %s, %zu\n", reg, expr->type_size);
        break;

    case EXPR_BUILTIN:
        if (strcmp(expr->name, "vec_new") == 0) {
            fprintf(out, "    mov rdi, %d\n",
                    expr->elem_size > 0 ? expr->elem_size : 1);
            emit_arena_ctx(out, expr->base_slot, expr->used_slot,
                           expr->capacity);
            fprintf(out, "    call ess_vec_new\n");
        } else if (strcmp(expr->name, "argc") == 0) {
            fprintf(out, "    mov rax, [rel ess_argc]\n");
        } else if (strcmp(expr->name, "argv") == 0) {
            emit_expr(out, expr->args[0], "rdx");
            fprintf(out, "    mov rax, [rel ess_argv]\n");
            fprintf(out, "    mov rax, [rax + rdx*8]\n");
        } else if (strcmp(expr->name, "sys_open") == 0) {
            if (ms_abi) {
                emit_ms_call(out, expr->args, expr->arg_count, "ess_sys_open");
            } else {
                emit_expr(out, expr->args[0], "rdi");
                emit_expr(out, expr->args[1], "rsi");
                fprintf(out, "    call ess_sys_open\n");
            }
        } else if (strcmp(expr->name, "sys_read") == 0) {
            if (ms_abi) {
                emit_ms_call(out, expr->args, expr->arg_count, "ess_sys_read");
            } else {
                emit_expr(out, expr->args[0], "rdi");
                emit_expr(out, expr->args[1], "rsi");
                emit_expr(out, expr->args[2], "rdx");
                fprintf(out, "    call ess_sys_read\n");
            }
        } else if (strcmp(expr->name, "sys_run") == 0) {
            if (ms_abi) {
                emit_ms_call(out, expr->args, expr->arg_count, "ess_sys_run");
            } else {
                emit_expr(out, expr->args[0], "rdi");
                fprintf(out, "    call ess_sys_run\n");
            }
        } else if (strcmp(expr->name, "sys_close") == 0) {
            if (ms_abi) {
                emit_ms_call(out, expr->args, expr->arg_count, "ess_sys_close");
            } else {
                emit_expr(out, expr->args[0], "rdi");
                fprintf(out, "    call ess_sys_close\n");
            }
        } else if (strcmp(expr->name, "sys_socket") == 0) {
            if (ms_abi) {
                emit_ms_call(out, expr->args, expr->arg_count, "ess_sys_socket");
            } else {
                emit_expr(out, expr->args[0], "rdi");
                emit_expr(out, expr->args[1], "rsi");
                emit_expr(out, expr->args[2], "rdx");
                fprintf(out, "    call ess_sys_socket\n");
            }
        } else if (strcmp(expr->name, "sys_bind") == 0) {
            if (ms_abi) {
                emit_ms_call(out, expr->args, expr->arg_count, "ess_sys_bind");
            } else {
                emit_expr(out, expr->args[0], "rdi");
                emit_expr(out, expr->args[1], "rsi");
                emit_expr(out, expr->args[2], "rdx");
                fprintf(out, "    call ess_sys_bind\n");
            }
        } else if (strcmp(expr->name, "sys_listen") == 0) {
            if (ms_abi) {
                emit_ms_call(out, expr->args, expr->arg_count, "ess_sys_listen");
            } else {
                emit_expr(out, expr->args[0], "rdi");
                emit_expr(out, expr->args[1], "rsi");
                fprintf(out, "    call ess_sys_listen\n");
            }
        } else if (strcmp(expr->name, "sys_accept") == 0) {
            if (ms_abi) {
                emit_ms_call(out, expr->args, expr->arg_count, "ess_sys_accept");
            } else {
                emit_expr(out, expr->args[0], "rdi");
                emit_expr(out, expr->args[1], "rsi");
                emit_expr(out, expr->args[2], "rdx");
                fprintf(out, "    call ess_sys_accept\n");
            }
        } else if (strcmp(expr->name, "sys_setsockopt") == 0) {
            if (ms_abi) {
                emit_ms_call(out, expr->args, expr->arg_count, "ess_sys_setsockopt");
            } else {
                emit_expr(out, expr->args[0], "rdi");
                emit_expr(out, expr->args[1], "rsi");
                emit_expr(out, expr->args[2], "rdx");
                emit_expr(out, expr->args[3], "r10");
                emit_expr(out, expr->args[4], "r8");
                fprintf(out, "    call ess_sys_setsockopt\n");
            }
        } else if (strcmp(expr->name, "rdtsc") == 0) {
            fprintf(out, "    rdtsc\n");
            fprintf(out, "    shl rdx, 32\n");
            fprintf(out, "    or rax, rdx\n");
        }
        if (strcmp(reg, "rax") != 0) {
            fprintf(out, "    mov %s, rax\n", reg);
        }
        break;
    }
}

static void emit_str_operand(FILE *out, const Expr *expr)
{
    if (expr->kind == EXPR_STRING) {
        /* Convert a raw string literal into a session str value. */
        fprintf(out, "    lea rdi, [rel str_%zu]\n", expr->string_index);
        fprintf(out, "    mov rsi, %zu\n", expr->string_length);
        emit_arena_ctx(out, expr->base_slot, expr->used_slot, expr->capacity);
        fprintf(out, "    call ess_str_from_bytes\n");
        return;
    }
    emit_expr(out, expr, "rax");
}

static void emit_epilogue(FILE *out)
{
    fprintf(out, "    mov rsp, rbp\n");
    fprintf(out, "    pop rbp\n");
    fprintf(out, "    ret\n");
}

static int is_comparison(int op)
{
    return op == BINOP_EQ || op == BINOP_NE || op == BINOP_LT ||
           op == BINOP_LE || op == BINOP_GT || op == BINOP_GE;
}

/* Emits a branch to label when cond is false. */
static void emit_branch_false(FILE *out, const Expr *cond, const char *label)
{
    if (cond->kind == EXPR_BINARY && is_comparison(cond->op)) {
        const char *jump = NULL;
        switch (cond->op) {
        case BINOP_EQ: jump = "jne"; break;
        case BINOP_NE: jump = "je"; break;
        case BINOP_LT: jump = "jge"; break;
        case BINOP_LE: jump = "jg"; break;
        case BINOP_GT: jump = "jle"; break;
        case BINOP_GE: jump = "jl"; break;
        default: break;
        }
        emit_expr(out, cond->sub, "rax");
        fprintf(out, "    push rax\n");
        emit_expr(out, cond->right, "rax");
        fprintf(out, "    mov r11, rax\n");
        fprintf(out, "    pop rax\n");
        fprintf(out, "    cmp rax, r11\n");
        fprintf(out, "    %s %s\n", jump != NULL ? jump : "jmp", label);
    } else {
        emit_expr(out, cond, "rax");
        fprintf(out, "    test rax, rax\n");
        fprintf(out, "    jz %s\n", label);
    }
}

static void emit_stmt(FILE *out, const Stmt *stmt)
{
    static const char *arg_regs[3] = { "rdi", "rsi", "rdx" };
    size_t i;

    switch (stmt->kind) {
    case STMT_LET:
        if (!stmt->initialized &&
            (stmt->array_count > 0 || stmt->type == TYPE_STRUCT)) {
            /* Aggregate storage starts zeroed; fields are written later. */
            size_t k;
            for (k = 0; k < stmt->block_slots; ++k) {
                fprintf(out, "    mov qword [rbp-%zu], 0\n",
                        slot_offset(stmt->slot + stmt->block_slots - k - 1));
            }
            for (k = 0; k < stmt->init_count; ++k) {
                fprintf(out, "    lea r11, [rbp-%zu]\n",
                        slot_offset(stmt->slot + stmt->block_slots - 1));
                if (stmt->inits[k].offset > 0) {
                    fprintf(out, "    add r11, %zu\n", stmt->inits[k].offset);
                }
                fprintf(out, "    push r11\n");
                emit_expr(out, stmt->inits[k].value, "rax");
                fprintf(out, "    pop r11\n");
                emit_store_rax(out, stmt->inits[k].elem_size,
                               stmt->inits[k].endian,
                               stmt->inits[k].width);
            }
            break;
        }
        if (stmt->type == TYPE_STR) {
            emit_str_operand(out, &stmt->value);
        } else if (stmt->type == TYPE_VEC) {
            emit_expr(out, &stmt->value, "rax");
        } else {
            emit_expr(out, &stmt->value, "rax");
            if (stmt->type != TYPE_PTR &&
                endian_needs_swap(stmt->endian, stmt->width)) {
                emit_byte_swap(out, "rax", width_bytes(stmt->width));
            }
        }
        fprintf(out, "    mov [rbp-%zu], rax\n", slot_offset(stmt->slot));
        break;

    case STMT_REG:
        emit_expr(out, &stmt->value, stmt->reg_name);
        if (stmt->type != TYPE_PTR && endian_needs_swap(stmt->endian, stmt->width)) {
            emit_byte_swap(out, stmt->reg_name, width_bytes(stmt->width));
        }
        break;

    case STMT_ASSIGN: {
        const char *target = stmt->reg_name != NULL ? stmt->reg_name : "rax";
        if (stmt->field != NULL) {
            if (stmt->base_is_ptr) {
                if (stmt->reg_name != NULL) {
                    fprintf(out, "    mov r11, %s\n", stmt->reg_name);
                } else {
                    fprintf(out, "    mov r11, [rbp-%zu]\n",
                            slot_offset(stmt->slot));
                }
            } else {
                fprintf(out, "    lea r11, [rbp-%zu]\n",
                        slot_offset(stmt->slot + stmt->block_slots - 1));
            }
            if (stmt->field_offset > 0) {
                fprintf(out, "    add r11, %zu\n", stmt->field_offset);
            }
            fprintf(out, "    push r11\n");
            emit_expr(out, &stmt->value, "rax");
            fprintf(out, "    pop r11\n");
            emit_store_rax(out, stmt->elem_size, stmt->endian, stmt->width);
            break;
        }
        if (stmt->type == TYPE_STR) {
            emit_str_operand(out, &stmt->value);
            fprintf(out, "    mov [rbp-%zu], rax\n", slot_offset(stmt->slot));
            break;
        }
        if (stmt->type == TYPE_VEC) {
            emit_expr(out, &stmt->value, "rax");
            fprintf(out, "    mov [rbp-%zu], rax\n", slot_offset(stmt->slot));
            break;
        }
        emit_expr(out, &stmt->value, target);
        if (stmt->type != TYPE_PTR && endian_needs_swap(stmt->endian, stmt->width)) {
            emit_byte_swap(out, target, width_bytes(stmt->width));
        }
        if (stmt->reg_name == NULL) {
            fprintf(out, "    mov [rbp-%zu], rax\n", slot_offset(stmt->slot));
        }
        break;
    }

    case STMT_VEC_PUSH:
        /* vec.push(value): append one scalar, growing inside the session. */
        emit_expr(out, &stmt->value, "rsi");
        fprintf(out, "    mov rdi, [rbp-%zu]\n", slot_offset(stmt->slot));
        emit_arena_ctx(out, stmt->base_slot, stmt->used_slot, stmt->capacity);
        fprintf(out, "    call ess_vec_push\n");
        break;

    case STMT_INDEX_SET:
        if (stmt->base_is_vec) {
            /* vec<T>[i] = x scales the index by element width. */
            emit_expr(out, &stmt->index, "r10");
            if (stmt->elem_size > 1) {
                fprintf(out, "    imul r10, %d\n", stmt->elem_size);
            }
            emit_expr(out, &stmt->value, "rax");
            fprintf(out, "    mov rdx, [rbp-%zu]\n", slot_offset(stmt->slot));
            fprintf(out, "    mov rdx, [rdx]\n");      /* data pointer */
            fprintf(out, "    add rdx, r10\n");
            if (stmt->elem_size == 2) {
                fprintf(out, "    mov [rdx], ax\n");
            } else if (stmt->elem_size == 4) {
                fprintf(out, "    mov [rdx], eax\n");
            } else if (stmt->elem_size == 8) {
                fprintf(out, "    mov [rdx], rax\n");
            } else {
                fprintf(out, "    mov [rdx], al\n");
            }
            break;
        }
        if (stmt->base_is_array) {
            fprintf(out, "    lea r11, [rbp-%zu]\n",
                    slot_offset(stmt->slot + stmt->block_slots - 1));
        } else if (stmt->reg_name != NULL) {
            fprintf(out, "    mov r11, %s\n", stmt->reg_name);
        } else {
            fprintf(out, "    mov r11, [rbp-%zu]\n", slot_offset(stmt->slot));
        }
        fprintf(out, "    push r11\n");
        emit_expr(out, &stmt->index, "rdx");
        if (stmt->stride > 1) {
            fprintf(out, "    imul rdx, %zu\n", stmt->stride);
        }
        fprintf(out, "    pop r11\n");
        fprintf(out, "    add r11, rdx\n");
        if (stmt->field != NULL && stmt->field_offset > 0) {
            fprintf(out, "    add r11, %zu\n", stmt->field_offset);
        }
        fprintf(out, "    push r11\n");
        emit_expr(out, &stmt->value, "rax");
        fprintf(out, "    pop r11\n");
        emit_store_rax(out, stmt->elem_size, stmt->endian, stmt->width);
        break;

    case STMT_RAW:
        /* Direct machine bytes, emitted verbatim into the instruction stream. */
        for (i = 0; i < stmt->byte_count; ++i) {
            fprintf(out, "    db 0x%02X\n",
                    (unsigned int)stmt->bytes[i].int_value);
        }
        break;

    case STMT_ASM:
        for (i = 0; i < stmt->asm_count; ++i) {
            fprintf(out, "    %s\n", stmt->asm_lines[i]);
        }
        break;

    case STMT_CALL: {
        const char *helper = "ess_sys_write";
        if (stmt->user_call) {
            Expr **argv = NULL;
            if (stmt->arg_count > 0) {
                argv = (Expr **)ess_malloc(stmt->arg_count * sizeof(*argv));
                for (i = 0; i < stmt->arg_count; ++i) {
                    argv[i] = &stmt->args[i];
                }
            }
            emit_user_call(out, stmt->name, argv, stmt->arg_count);
            free(argv);
            break;
        }
        if (strcmp(stmt->name, "send_buffer") == 0) {
            /* Ownership sink: consumes the value, emits no code. */
            fprintf(out, "    ; send_buffer consumed ownership\n");
            break;
        }
        if (strcmp(stmt->name, "sys_open") == 0) helper = "ess_sys_open";
        else if (strcmp(stmt->name, "sys_read") == 0) helper = "ess_sys_read";
        else if (strcmp(stmt->name, "sys_close") == 0) helper = "ess_sys_close";
        else if (strcmp(stmt->name, "sys_run") == 0) helper = "ess_sys_run";
        else if (strcmp(stmt->name, "sys_exit") == 0) helper = "ess_exit";
        if (ms_abi) {
            Expr *argv[8];
            size_t n = stmt->arg_count;
            size_t a;
            if (n > 8) n = 8;
            for (a = 0; a < n; ++a) {
                argv[a] = &stmt->args[a];
            }
            emit_ms_call(out, argv, stmt->arg_count, helper);
        } else {
            for (i = 0; i < stmt->arg_count && i < 3; ++i) {
                emit_expr(out, &stmt->args[i], arg_regs[i]);
            }
            fprintf(out, "    call %s\n", helper);
        }
        break;
    }

    case STMT_ASSERT:
        /* The analyzer lowers assert into if + sys_write + sys_exit. */
        break;

    case STMT_RET:
        emit_expr(out, &stmt->value, "rax");
        emit_session_cleanup_all(out);
        emit_epilogue(out);
        break;

    case STMT_BLOCK:
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    sub rsp, %zu\n", stmt->stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    add rsp, %zu\n", stmt->stack_bytes); /* scope exit */
        }
        break;

    case STMT_HIGH:
    case STMT_LOW:
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    sub rsp, %zu\n", stmt->stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    add rsp, %zu\n", stmt->stack_bytes); /* scope exit */
        }
        break;

    case STMT_SESSION:
        fprintf(out, "    sub rsp, %zu\n", stmt->stack_bytes);
        if (ms_abi) {
            fprintf(out, "    mov rcx, %lld\n", stmt->capacity);
            fprintf(out, "    sub rsp, 32\n");
            fprintf(out, "    call ess_arena_create\n");
            fprintf(out, "    add rsp, 32\n");
        } else {
            fprintf(out, "    mov rdi, %lld\n", stmt->capacity);
            fprintf(out, "    call ess_arena_create\n");
        }
        fprintf(out, "    mov [rbp-%zu], rax\n", slot_offset(stmt->base_slot));
        fprintf(out, "    mov qword [rbp-%zu], 0\n", slot_offset(stmt->used_slot));
        if (session_runtime_depth < MAX_SESSION_NESTING) {
            session_frames[session_runtime_depth].base_slot = stmt->base_slot;
            session_frames[session_runtime_depth].used_slot = stmt->used_slot;
            session_frames[session_runtime_depth].capacity = stmt->capacity;
            ++session_runtime_depth;
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        /* Session teardown releases every high-level allocation at once. */
        if (session_runtime_depth > 0) {
            --session_runtime_depth;
        }
        emit_session_destroy(out, stmt->base_slot, stmt->capacity);
        fprintf(out, "    mov qword [rbp-%zu], 0\n", slot_offset(stmt->base_slot));
        fprintf(out, "    mov qword [rbp-%zu], 0\n", slot_offset(stmt->used_slot));
        fprintf(out, "    add rsp, %zu\n", stmt->stack_bytes);
        break;

    case STMT_ARENA:
        fprintf(out, "    sub rsp, %zu\n", stmt->stack_bytes);
        if (ms_abi) {
            fprintf(out, "    mov rcx, %lld\n", stmt->capacity);
            fprintf(out, "    sub rsp, 32\n");
            fprintf(out, "    call ess_arena_create\n");
            fprintf(out, "    add rsp, 32\n");
        } else {
            fprintf(out, "    mov rdi, %lld\n", stmt->capacity);
            fprintf(out, "    call ess_arena_create\n");
        }
        fprintf(out, "    mov [rbp-%zu], rax\n", slot_offset(stmt->base_slot));
        fprintf(out, "    mov qword [rbp-%zu], 0\n", slot_offset(stmt->used_slot));
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        /* Automatic cleanup injected immediately before the arena scope ends. */
        if (ms_abi) {
            fprintf(out, "    mov rcx, [rbp-%zu]\n", slot_offset(stmt->base_slot));
            fprintf(out, "    mov rdx, %lld\n", stmt->capacity);
            fprintf(out, "    sub rsp, 32\n");
            fprintf(out, "    call ess_arena_destroy\n");
            fprintf(out, "    add rsp, 32\n");
        } else {
            fprintf(out, "    mov rdi, [rbp-%zu]\n", slot_offset(stmt->base_slot));
            fprintf(out, "    mov rsi, %lld\n", stmt->capacity);
            fprintf(out, "    call ess_arena_destroy\n");
        }
        fprintf(out, "    mov qword [rbp-%zu], 0\n", slot_offset(stmt->base_slot));
        fprintf(out, "    mov qword [rbp-%zu], 0\n", slot_offset(stmt->used_slot));
        fprintf(out, "    add rsp, %zu\n", stmt->stack_bytes);
        break;

    case STMT_IF: {
        unsigned long id = ++label_counter;
        char otherwise[32];
        char end[32];
        snprintf(otherwise, sizeof(otherwise), ".if_else_%lu", id);
        snprintf(end, sizeof(end), ".if_end_%lu", id);
        emit_branch_false(out, &stmt->cond, stmt->else_count > 0 ? otherwise : end);
        if (stmt->then_stack_bytes > 0) {
            fprintf(out, "    sub rsp, %zu\n", stmt->then_stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->then_stack_bytes > 0) {
            fprintf(out, "    add rsp, %zu\n", stmt->then_stack_bytes);
        }
        if (stmt->else_count > 0) {
            fprintf(out, "    jmp %s\n", end);
            fprintf(out, "%s:\n", otherwise);
            if (stmt->else_stack_bytes > 0) {
                fprintf(out, "    sub rsp, %zu\n", stmt->else_stack_bytes);
            }
            for (i = 0; i < stmt->else_count; ++i) {
                emit_stmt(out, &stmt->else_body[i]);
            }
            if (stmt->else_stack_bytes > 0) {
                fprintf(out, "    add rsp, %zu\n", stmt->else_stack_bytes);
            }
        }
        fprintf(out, "%s:\n", end);
        break;
    }

    case STMT_WHILE: {
        unsigned long id = ++label_counter;
        char start[32];
        char end[32];
        snprintf(start, sizeof(start), ".while_%lu", id);
        snprintf(end, sizeof(end), ".while_end_%lu", id);
        fprintf(out, "%s:\n", start);
        emit_branch_false(out, &stmt->cond, end);
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    sub rsp, %zu\n", stmt->stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    add rsp, %zu\n", stmt->stack_bytes);
        }
        fprintf(out, "    jmp %s\n", start);
        fprintf(out, "%s:\n", end);
        break;
    }

    case STMT_SWITCH: {
        unsigned long id = ++label_counter;
        char end[32];
        int default_index = -1;
        snprintf(end, sizeof(end), ".switch_end_%lu", id);
        emit_expr(out, &stmt->cond, "rax");
        for (i = 0; i < stmt->case_count; ++i) {
            if (stmt->cases[i].is_default) {
                default_index = (int)i;
                continue;
            }
            if (stmt->cases[i].value >= -2147483648ll &&
                stmt->cases[i].value <= 2147483647ll) {
                fprintf(out, "    cmp rax, %lld\n", stmt->cases[i].value);
            } else {
                fprintf(out, "    mov r11, %lld\n", stmt->cases[i].value);
                fprintf(out, "    cmp rax, r11\n");
            }
            fprintf(out, "    je .switch_case_%lu_%zu\n", id, i);
        }
        if (default_index >= 0) {
            fprintf(out, "    jmp .switch_default_%lu\n", id);
        } else {
            fprintf(out, "    jmp %s\n", end);
        }
        for (i = 0; i < stmt->case_count; ++i) {
            if (stmt->cases[i].is_default) {
                fprintf(out, ".switch_default_%lu:\n", id);
            } else {
                fprintf(out, ".switch_case_%lu_%zu:\n", id, i);
            }
            if (stmt->cases[i].stack_bytes > 0) {
                fprintf(out, "    sub rsp, %zu\n", stmt->cases[i].stack_bytes);
            }
            {
                size_t s;
                for (s = 0; s < stmt->cases[i].body_count; ++s) {
                    emit_stmt(out, &stmt->cases[i].body[s]);
                }
            }
            if (stmt->cases[i].stack_bytes > 0) {
                fprintf(out, "    add rsp, %zu\n", stmt->cases[i].stack_bytes);
            }
            fprintf(out, "    jmp %s\n", end);
        }
        fprintf(out, "%s:\n", end);
        break;
    }
    }
}

static void emit_function(FILE *out, const Function *function)
{
    static const char *const arg_regs[6] = {
        "rdi", "rsi", "rdx", "rcx", "r8", "r9"
    };
    size_t i;

    fprintf(out, "%s:\n", function->name);
    fprintf(out, "    push rbp\n");
    fprintf(out, "    mov rbp, rsp\n");
    if (function->stack_bytes > 0) {
        fprintf(out, "    sub rsp, %zu\n", function->stack_bytes);
    }
    /* Materialize parameters into their analyzer-assigned slots. */
    for (i = 0; i < function->param_count; ++i) {
        if (ms_abi) {
            static const char *const ms_regs[4] = { "rcx", "rdx", "r8", "r9" };
            if (i < 4) {
                fprintf(out, "    mov [rbp-%zu], %s\n",
                        slot_offset(i), ms_regs[i]);
            } else {
                fprintf(out, "    mov rax, [rbp+%zu]\n", 48 + (i - 4) * 8);
                fprintf(out, "    mov [rbp-%zu], rax\n", slot_offset(i));
            }
        } else if (i < 6) {
            fprintf(out, "    mov [rbp-%zu], %s\n",
                    slot_offset(i), arg_regs[i]);
        } else {
            fprintf(out, "    mov rax, [rbp+%zu]\n", 16 + (i - 6) * 8);
            fprintf(out, "    mov [rbp-%zu], rax\n", slot_offset(i));
        }
    }
    for (i = 0; i < function->body_count; ++i) {
        emit_stmt(out, &function->body[i]);
    }
    fprintf(out, "    mov rax, 0\n");
    emit_epilogue(out);
}

static void emit_strings(FILE *out, const Program *program)
{
    size_t i;

    fprintf(out, "section .rodata\n");
    for (i = 0; i < program->string_count; ++i) {
        const StringLiteral *string = &program->strings[i];
        size_t j;

        fprintf(out, "str_%zu: ", i);
        if (string->length == 0) {
            fprintf(out, "db 0x00\n");
            continue;
        }
        for (j = 0; j < string->length; ++j) {
            if (j % 16 == 0) {
                fprintf(out, "%s0x%02X", j == 0 ? "db " : "\n    db ",
                        (unsigned char)string->bytes[j]);
            } else {
                fprintf(out, ", 0x%02X", (unsigned char)string->bytes[j]);
            }
        }
        fprintf(out, ", 0x00\n"); /* builtins such as sys_run need a C string */
    }
}

int codegen_x86_64(FILE *out, const Program *program, char *err, size_t err_size)
{
    size_t i;

    (void)err;
    (void)err_size;

    label_counter = 0;
    session_runtime_depth = 0;
    fprintf(out, "; Generated by essc -- E// x86-64 backend\n");
    fprintf(out, "default rel\n\n");

    for (i = 0; i < program->function_count; ++i) {
        if (program->functions[i].is_extern) {
            fprintf(out, "extern %s\n", program->functions[i].name);
        }
    }

    emit_strings(out, program);
    fprintf(out, "\nsection .text\n");

    platform_emit_program_entry(out, "main");
    fprintf(out, "\n");

    for (i = 0; i < program->function_count; ++i) {
        if (program->functions[i].is_extern) {
            continue;
        }
        emit_function(out, &program->functions[i]);
        fprintf(out, "\n");
    }

    platform_emit_exit_helper(out);
    fprintf(out, "\n");
    platform_emit_write_helper(out);
    fprintf(out, "\n");
    platform_emit_io_helpers(out);
    fprintf(out, "\n");
    platform_emit_net_helpers(out);
    fprintf(out, "\n");
    platform_emit_process_helpers(out);
    fprintf(out, "\n");
    platform_emit_arena_helpers(out);
    return 1;
}
