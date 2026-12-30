#include "codegen_x86_32.h"

#include "common.h"
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned long label_counter = 0;

#define MAX_SESSION_NESTING 64

typedef struct {
    size_t base_slot;
    size_t used_slot;
    long long capacity;
} SessionFrame;

static SessionFrame session_frames[MAX_SESSION_NESTING];
static int session_runtime_depth = 0;

/* The native x86-32 backend always writes memory in host (little-endian)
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
        "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp", "esp"
    };
    static const char *d[] = {
        "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp", "esp"
    };
    static const char *w[] = {
        "ax", "bx", "cx", "dx", "si", "di", "bp", "sp"
    };
    static const char *b[] = {
        "al", "bl", "cl", "dl", "sil", "dil", "bpl", "spl"
    };
    size_t i;

    for (i = 0; i < sizeof(q) / sizeof(q[0]); ++i) {
        if (strcmp(reg, q[i]) == 0) {
            if (bytes == 1) return b[i];
            if (bytes == 2) return w[i];
            return d[i];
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
    }
}

/* Stack frame (after "push ebp"):
 *   [ebp-4], [ebp-8], ... are compiler-assigned slots.
 * Each scope allocates its own slots with "sub esp, N" (N a multiple of 16)
 * and releases them with "add esp, N" just before its closing brace.
 * Arena scopes reset the static bump allocator and zero the arena slots.
 * Register-bound variables live in their physical register and use no slot. */

static size_t slot_offset(size_t slot)
{
    return 4 * (slot + 1);
}

/* Session arena context shared by @high runtime helpers:
 * edx = base address, ecx = address of used-byte slot, esi = capacity. */
static void emit_arena_ctx(FILE *out, size_t base_slot, size_t used_slot,
                           long long capacity)
{
    fprintf(out, "    mov edx, [ebp-%zu]\n", slot_offset(base_slot));
    fprintf(out, "    lea ecx, [ebp-%zu]\n", slot_offset(used_slot));
    fprintf(out, "    mov esi, %u\n", (unsigned int)capacity);
}

static void emit_session_destroy(FILE *out, size_t base_slot,
                                 long long capacity)
{
    fprintf(out, "    mov ebx, [ebp-%zu]\n", slot_offset(base_slot));
    fprintf(out, "    mov ecx, %u\n", (unsigned int)capacity);
    fprintf(out, "    call ess_arena_destroy\n");
}

/* Release every session opened inside the current function on an early ret. */
static void emit_session_cleanup_all(FILE *out)
{
    int i;
    if (session_runtime_depth == 0) {
        return;
    }
    fprintf(out, "    push eax\n"); /* preserve return value */
    for (i = session_runtime_depth - 1; i >= 0; --i) {
        emit_session_destroy(out, session_frames[i].base_slot,
                             session_frames[i].capacity);
    }
    fprintf(out, "    pop eax\n");
}

static void emit_expr(FILE *out, const Expr *expr, const char *reg);
static void emit_str_operand(FILE *out, const Expr *expr);

static int expr_is_aggregate(const Expr *expr)
{
    return expr->array_count > 0 || expr->type == TYPE_STRUCT;
}

/* Aggregate address into esi, then copied to dest. Slots are 4 bytes. */
static void emit_aggregate_addr(FILE *out, const Expr *expr, const char *dest)
{
    if (expr->kind == EXPR_IDENT) {
        if (expr->reg_name != NULL) {
            fprintf(out, "    mov esi, %s\n", expr->reg_name);
        } else {
            fprintf(out, "    lea esi, [ebp-%zu]\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
        }
    } else if (expr->kind == EXPR_INDEX) {
        if (expr->reg_name != NULL) {
            fprintf(out, "    mov esi, %s\n", expr->reg_name);
        } else if (expr->base_is_array) {
            fprintf(out, "    lea esi, [ebp-%zu]\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
        } else {
            fprintf(out, "    mov esi, [ebp-%zu]\n", slot_offset(expr->slot));
        }
        fprintf(out, "    push esi\n");
        emit_expr(out, expr->sub, "edx");
        if (expr->stride > 1) {
            fprintf(out, "    imul edx, %zu\n", expr->stride);
        }
        fprintf(out, "    pop esi\n");
        fprintf(out, "    add esi, edx\n");
    } else if (expr->kind == EXPR_FIELD) {
        if (expr->sub != NULL) {
            if (expr->reg_name != NULL) {
                fprintf(out, "    mov esi, %s\n", expr->reg_name);
            } else if (expr->base_is_array) {
                fprintf(out, "    lea esi, [ebp-%zu]\n",
                        slot_offset(expr->slot + expr->block_slots - 1));
            } else {
                fprintf(out, "    mov esi, [ebp-%zu]\n", slot_offset(expr->slot));
            }
            fprintf(out, "    push esi\n");
            emit_expr(out, expr->sub, "edx");
            if (expr->stride > 1) {
                fprintf(out, "    imul edx, %zu\n", expr->stride);
            }
            fprintf(out, "    pop esi\n");
            fprintf(out, "    add esi, edx\n");
        } else if (expr->base_is_ptr) {
            if (expr->reg_name != NULL) {
                fprintf(out, "    mov esi, %s\n", expr->reg_name);
            } else {
                fprintf(out, "    mov esi, [ebp-%zu]\n", slot_offset(expr->slot));
            }
        } else {
            fprintf(out, "    lea esi, [ebp-%zu]\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
        }
        if (expr->field_offset > 0) {
            fprintf(out, "    add esi, %zu\n", expr->field_offset);
        }
    }
    if (strcmp(dest, "esi") != 0) {
        fprintf(out, "    mov %s, esi\n", dest);
    }
}

static void emit_load_addr(FILE *out, const char *reg, int bytes,
                           int endian, int width)
{
    const char *dst = strcmp(reg, "esi") == 0 ? "eax" : reg;

    if (bytes == 1) {
        fprintf(out, "    movzx %s, byte [esi]\n", dst);
    } else if (bytes == 2) {
        fprintf(out, "    movzx %s, word [esi]\n", dst);
    } else {
        fprintf(out, "    mov %s, dword [esi]\n", reg_of_size(dst, 4));
    }
    if (endian_needs_swap(endian, width)) {
        emit_byte_swap(out, dst, bytes > 4 ? 4 : bytes);
    }
    if (strcmp(dst, reg) != 0) {
        fprintf(out, "    mov %s, %s\n", reg, dst);
    }
}

static void emit_store_eax(FILE *out, int bytes, int endian, int width)
{
    if (endian_needs_swap(endian, width)) {
        emit_byte_swap(out, "eax", bytes > 4 ? 4 : bytes);
    }
    if (bytes == 1) {
        fprintf(out, "    mov [esi], al\n");
    } else if (bytes == 2) {
        fprintf(out, "    mov [esi], ax\n");
    } else {
        fprintf(out, "    mov [esi], eax\n");
    }
}

/* E//-to-E// call sequence for user-defined functions: arguments are
 * evaluated left to right into an aligned outgoing area and passed on the
 * stack (cdecl order), with the return value in eax. */
static void emit_user_call(FILE *out, const char *name, Expr *const *args,
                           size_t arg_count)
{
    size_t frame = ((arg_count * 4 + 15) / 16) * 16;
    size_t i;

    if (frame > 0) {
        fprintf(out, "    sub esp, %zu\n", frame);
    }
    for (i = 0; i < arg_count; ++i) {
        emit_expr(out, args[i], "eax");
        fprintf(out, "    mov [esp + %zu], eax\n", i * 4);
    }
    fprintf(out, "    call %s\n", name);
    if (frame > 0) {
        fprintf(out, "    add esp, %zu\n", frame);
    }
}

static void emit_expr(FILE *out, const Expr *expr, const char *reg)
{
    switch (expr->kind) {
    case EXPR_INT:
        fprintf(out, "    mov %s, %u\n", reg, (unsigned int)expr->int_value);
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
            fprintf(out, "    mov %s, [ebp-%zu]\n", reg, slot_offset(expr->slot));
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
            fprintf(out, "    mov %s, [ebp-%zu]\n", reg, slot_offset(expr->slot));
        }
        if (expr->type != TYPE_PTR && endian_needs_swap(expr->endian, expr->width)) {
            emit_byte_swap(out, reg, width_bytes(expr->width));
        }
        break;

    case EXPR_INDEX:
        if (expr->base_is_vec) {
            /* vec<T> indexing scales by element size; data pointer lives
             * in word 0 of the session-allocated vector header. */
            emit_expr(out, expr->sub, "edx"); /* element index */
            fprintf(out, "    mov esi, [ebp-%zu]\n", slot_offset(expr->slot));
            fprintf(out, "    mov esi, [esi]\n");      /* data pointer */
            if (expr->elem_size > 1) {
                fprintf(out, "    imul edx, %d\n", expr->elem_size);
            }
            fprintf(out, "    add esi, edx\n");
            if (expr->elem_size == 2) {
                fprintf(out, "    movzx %s, word [esi]\n", reg);
            } else if (expr->elem_size == 4) {
                fprintf(out, "    mov %s, dword [esi]\n", reg_of_size(reg, 4));
            } else if (expr->elem_size == 8) {
                fprintf(out, "    mov %s, dword [esi]\n", reg);
            } else {
                fprintf(out, "    movzx %s, byte [esi]\n", reg);
            }
            break;
        }
        emit_aggregate_addr(out, expr, "esi");
        if (expr->type == TYPE_STRUCT) {
            if (strcmp(reg, "esi") != 0) {
                fprintf(out, "    mov %s, esi\n", reg);
            }
        } else {
            emit_load_addr(out, reg, expr->elem_size, expr->endian,
                           expr->elem_size * 8);
        }
        break;

    case EXPR_ALLOC:
        emit_expr(out, expr->sub, "edx");                  /* requested size */
        fprintf(out, "    test edx, edx\n");
        fprintf(out, "    js ess_arena_overflow\n");       /* negative size */
        fprintf(out, "    mov ecx, [ebp-%zu]\n", slot_offset(expr->used_slot));
        fprintf(out, "    mov eax, %u\n", (unsigned int)expr->capacity);
        fprintf(out, "    sub eax, ecx\n");                /* used > capacity? */
        fprintf(out, "    jc ess_arena_overflow\n");
        fprintf(out, "    cmp edx, eax\n");
        fprintf(out, "    ja ess_arena_overflow\n");       /* size > remaining */
        fprintf(out, "    mov eax, [ebp-%zu]\n", slot_offset(expr->base_slot));
        fprintf(out, "    add eax, ecx\n");                /* base + old used */
        fprintf(out, "    add ecx, edx\n");                /* new used offset */
        fprintf(out, "    mov [ebp-%zu], ecx\n", slot_offset(expr->used_slot));
        if (strcmp(reg, "eax") != 0) {
            fprintf(out, "    mov %s, eax\n", reg);
        }
        break;

    case EXPR_BINARY:
        if (expr->op == BINOP_ADD && expr->str_concat) {
            /* String concatenation allocates a new header + byte buffer in
             * the enclosing session arena. */
            emit_str_operand(out, expr->sub);              /* left str */
            fprintf(out, "    push eax\n");
            emit_str_operand(out, expr->right);            /* right str */
            fprintf(out, "    mov ecx, eax\n");
            fprintf(out, "    pop ebx\n");
            emit_arena_ctx(out, expr->base_slot, expr->used_slot,
                           expr->capacity);
            fprintf(out, "    call ess_str_concat\n");
            if (strcmp(reg, "eax") != 0) {
                fprintf(out, "    mov %s, eax\n", reg);
            }
            break;
        }
        emit_expr(out, expr->sub, "eax");                  /* left */
        fprintf(out, "    push eax\n");
        emit_expr(out, expr->right, "eax");                /* right */
        fprintf(out, "    mov esi, eax\n");
        fprintf(out, "    pop eax\n");
        if (expr->op == BINOP_ADD) {
            fprintf(out, "    add eax, esi\n");
        } else if (expr->op == BINOP_SUB) {
            fprintf(out, "    sub eax, esi\n");
        } else if (expr->op == BINOP_MUL) {
            fprintf(out, "    imul eax, esi\n");
        } else if (expr->op == BINOP_DIV || expr->op == BINOP_MOD) {
            fprintf(out, "    xor edx, edx\n");
            fprintf(out, "    div esi\n");
            if (expr->op == BINOP_MOD) {
                fprintf(out, "    mov eax, edx\n");
            }
        } else if (expr->op == BINOP_SHL || expr->op == BINOP_SHR) {
            fprintf(out, "    mov ecx, esi\n");
            fprintf(out, "    %s eax, cl\n",
                    expr->op == BINOP_SHL ? "shl" : "shr");
        } else if (expr->op == BINOP_AND) {
            fprintf(out, "    and eax, esi\n");
        } else if (expr->op == BINOP_OR) {
            fprintf(out, "    or eax, esi\n");
        } else if (expr->op == BINOP_XOR) {
            fprintf(out, "    xor eax, esi\n");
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
            fprintf(out, "    cmp eax, esi\n");
            fprintf(out, "    %s al\n", set != NULL ? set : "sete");
            fprintf(out, "    movzx eax, al\n");
        }
        if (strcmp(reg, "eax") != 0) {
            fprintf(out, "    mov %s, eax\n", reg);
        }
        break;

    case EXPR_UNARY:
        emit_expr(out, expr->sub, "eax");
        if (expr->op == UNOP_NEG) {
            fprintf(out, "    neg eax\n");
        } else if (expr->op == UNOP_NOT) {
            fprintf(out, "    test eax, eax\n");
            fprintf(out, "    sete al\n");
            fprintf(out, "    movzx eax, al\n");
        } else {
            fprintf(out, "    not eax\n");
        }
        if (strcmp(reg, "eax") != 0) {
            fprintf(out, "    mov %s, eax\n", reg);
        }
        break;

    case EXPR_CALL:
        emit_user_call(out, expr->name, expr->args, expr->arg_count);
        if (strcmp(reg, "eax") != 0) {
            fprintf(out, "    mov %s, eax\n", reg);
        }
        break;

    case EXPR_BITPACK: {
        const BitStruct *layout = expr->layout;
        size_t value_index = 0;
        size_t cursor = 0; /* bits consumed from the low (little) or high end */
        size_t i;
        int big = expr->endian == ENDIAN_BIG;

        fprintf(out, "    mov eax, 0\n");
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
            fprintf(out, "    push eax\n");
            emit_expr(out, expr->items[value_index], "esi");
            if (field->width < 64) {
                fprintf(out, "    mov edx, 0x%llX\n",
                        (unsigned long long)((1ULL << field->width) - 1ULL));
                fprintf(out, "    and esi, edx\n");
            }
            if (shift > 0) {
                fprintf(out, "    shl esi, %zu\n", shift);
            }
            fprintf(out, "    pop eax\n");
            fprintf(out, "    or eax, esi\n");
            cursor += (size_t)field->width;
            ++value_index;
        }
        if (strcmp(reg, "eax") != 0) {
            fprintf(out, "    mov %s, eax\n", reg);
        }
        break;
    }

    case EXPR_FIELD:
        if (expr->field_is_meta) {
            fprintf(out, "    mov eax, [ebp-%zu]\n", slot_offset(expr->slot));
            if (strcmp(expr->field, "ptr") == 0) {
                /* str.ptr: byte pointer at offset 0 in the session header. */
                fprintf(out, "    mov eax, [eax]\n");
            } else if (strcmp(expr->field, "len") == 0) {
                /* str.len / vec.len share the length word at offset 8. */
                fprintf(out, "    mov eax, [eax + 8]\n");
            }
            if (strcmp(reg, "eax") != 0) {
                fprintf(out, "    mov %s, eax\n", reg);
            }
            break;
        }
        emit_aggregate_addr(out, expr, "esi");
        if (expr->type == TYPE_STRUCT || expr->array_count > 0) {
            if (strcmp(reg, "esi") != 0) {
                fprintf(out, "    mov %s, esi\n", reg);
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
            fprintf(out, "    mov ebx, %d\n",
                    expr->elem_size > 0 ? expr->elem_size : 1);
            emit_arena_ctx(out, expr->base_slot, expr->used_slot,
                           expr->capacity);
            fprintf(out, "    call ess_vec_new\n");
        } else if (strcmp(expr->name, "argc") == 0) {
            fprintf(out, "    mov eax, [rel ess_argc]\n");
        } else if (strcmp(expr->name, "argv") == 0) {
            emit_expr(out, expr->args[0], "edx");
            fprintf(out, "    mov eax, [rel ess_argv]\n");
            fprintf(out, "    mov eax, [eax + edx*8]\n");
        } else if (strcmp(expr->name, "sys_open") == 0) {
            emit_expr(out, expr->args[0], "ebx");
            emit_expr(out, expr->args[1], "ecx");
            fprintf(out, "    call ess_sys_open\n");
        } else if (strcmp(expr->name, "sys_read") == 0) {
            emit_expr(out, expr->args[0], "ebx");
            emit_expr(out, expr->args[1], "ecx");
            emit_expr(out, expr->args[2], "edx");
            fprintf(out, "    call ess_sys_read\n");
        } else if (strcmp(expr->name, "sys_run") == 0) {
            emit_expr(out, expr->args[0], "ebx");
            fprintf(out, "    call ess_sys_run\n");
        } else if (strcmp(expr->name, "sys_close") == 0) {
            emit_expr(out, expr->args[0], "ebx");
            fprintf(out, "    call ess_sys_close\n");
        } else if (strcmp(expr->name, "sys_socket") == 0) {
            emit_expr(out, expr->args[0], "ebx");
            emit_expr(out, expr->args[1], "ecx");
            emit_expr(out, expr->args[2], "edx");
            fprintf(out, "    call ess_sys_socket\n");
        } else if (strcmp(expr->name, "sys_bind") == 0) {
            emit_expr(out, expr->args[0], "ebx");
            emit_expr(out, expr->args[1], "ecx");
            emit_expr(out, expr->args[2], "edx");
            fprintf(out, "    call ess_sys_bind\n");
        } else if (strcmp(expr->name, "sys_listen") == 0) {
            emit_expr(out, expr->args[0], "ebx");
            emit_expr(out, expr->args[1], "ecx");
            fprintf(out, "    call ess_sys_listen\n");
        } else if (strcmp(expr->name, "sys_accept") == 0) {
            emit_expr(out, expr->args[0], "ebx");
            emit_expr(out, expr->args[1], "ecx");
            emit_expr(out, expr->args[2], "edx");
            fprintf(out, "    call ess_sys_accept\n");
        } else if (strcmp(expr->name, "sys_setsockopt") == 0) {
            emit_expr(out, expr->args[0], "ebx");
            emit_expr(out, expr->args[1], "ecx");
            emit_expr(out, expr->args[2], "edx");
            emit_expr(out, expr->args[3], "edi");
            emit_expr(out, expr->args[4], "esi");
            fprintf(out, "    call ess_sys_setsockopt\n");
        } else if (strcmp(expr->name, "rdtsc") == 0) {
            fprintf(out, "    rdtsc\n");
            fprintf(out, "    or eax, edx\n");
        }
        if (strcmp(reg, "eax") != 0) {
            fprintf(out, "    mov %s, eax\n", reg);
        }
        break;
    }
}

static void emit_str_operand(FILE *out, const Expr *expr)
{
    if (expr->kind == EXPR_STRING) {
        /* Convert a raw string literal into a session str value. */
        fprintf(out, "    lea ebx, [rel str_%zu]\n", expr->string_index);
        fprintf(out, "    mov ecx, %zu\n", expr->string_length);
        emit_arena_ctx(out, expr->base_slot, expr->used_slot, expr->capacity);
        fprintf(out, "    call ess_str_from_bytes\n");
        return;
    }
    emit_expr(out, expr, "eax");
}

static void emit_epilogue(FILE *out)
{
    fprintf(out, "    mov esp, ebp\n");
    fprintf(out, "    pop ebp\n");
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
        emit_expr(out, cond->sub, "eax");
        fprintf(out, "    push eax\n");
        emit_expr(out, cond->right, "eax");
        fprintf(out, "    mov esi, eax\n");
        fprintf(out, "    pop eax\n");
        fprintf(out, "    cmp eax, esi\n");
        fprintf(out, "    %s %s\n", jump != NULL ? jump : "jmp", label);
    } else {
        emit_expr(out, cond, "eax");
        fprintf(out, "    test eax, eax\n");
        fprintf(out, "    jz %s\n", label);
    }
}

static void emit_stmt(FILE *out, const Stmt *stmt)
{
    static const char *arg_regs[3] = { "ebx", "ecx", "edx" };
    size_t i;

    switch (stmt->kind) {
    case STMT_LET:
        if (!stmt->initialized &&
            (stmt->array_count > 0 || stmt->type == TYPE_STRUCT)) {
            size_t k;
            for (k = 0; k < stmt->block_slots; ++k) {
                fprintf(out, "    mov dword [ebp-%zu], 0\n",
                        slot_offset(stmt->slot + stmt->block_slots - k - 1));
            }
            for (k = 0; k < stmt->init_count; ++k) {
                fprintf(out, "    lea esi, [ebp-%zu]\n",
                        slot_offset(stmt->slot + stmt->block_slots - 1));
                if (stmt->inits[k].offset > 0) {
                    fprintf(out, "    add esi, %zu\n", stmt->inits[k].offset);
                }
                fprintf(out, "    push esi\n");
                emit_expr(out, stmt->inits[k].value, "eax");
                fprintf(out, "    pop esi\n");
                emit_store_eax(out, stmt->inits[k].elem_size,
                               stmt->inits[k].endian,
                               stmt->inits[k].width);
            }
            break;
        }
        if (stmt->type == TYPE_STR) {
            emit_str_operand(out, &stmt->value);
        } else if (stmt->type == TYPE_VEC) {
            emit_expr(out, &stmt->value, "eax");
        } else {
            emit_expr(out, &stmt->value, "eax");
            if (stmt->type != TYPE_PTR &&
                endian_needs_swap(stmt->endian, stmt->width)) {
                emit_byte_swap(out, "eax", width_bytes(stmt->width));
            }
        }
        fprintf(out, "    mov [ebp-%zu], eax\n", slot_offset(stmt->slot));
        break;

    case STMT_REG:
        emit_expr(out, &stmt->value, stmt->reg_name);
        if (stmt->type != TYPE_PTR && endian_needs_swap(stmt->endian, stmt->width)) {
            emit_byte_swap(out, stmt->reg_name, width_bytes(stmt->width));
        }
        break;

    case STMT_ASSIGN: {
        const char *target = stmt->reg_name != NULL ? stmt->reg_name : "eax";
        if (stmt->field != NULL) {
            if (stmt->base_is_ptr) {
                if (stmt->reg_name != NULL) {
                    fprintf(out, "    mov esi, %s\n", stmt->reg_name);
                } else {
                    fprintf(out, "    mov esi, [ebp-%zu]\n",
                            slot_offset(stmt->slot));
                }
            } else {
                fprintf(out, "    lea esi, [ebp-%zu]\n",
                        slot_offset(stmt->slot + stmt->block_slots - 1));
            }
            if (stmt->field_offset > 0) {
                fprintf(out, "    add esi, %zu\n", stmt->field_offset);
            }
            fprintf(out, "    push esi\n");
            emit_expr(out, &stmt->value, "eax");
            fprintf(out, "    pop esi\n");
            emit_store_eax(out, stmt->elem_size, stmt->endian, stmt->width);
            break;
        }
        if (stmt->type == TYPE_STR) {
            emit_str_operand(out, &stmt->value);
            fprintf(out, "    mov [ebp-%zu], eax\n", slot_offset(stmt->slot));
            break;
        }
        if (stmt->type == TYPE_VEC) {
            emit_expr(out, &stmt->value, "eax");
            fprintf(out, "    mov [ebp-%zu], eax\n", slot_offset(stmt->slot));
            break;
        }
        emit_expr(out, &stmt->value, target);
        if (stmt->type != TYPE_PTR && endian_needs_swap(stmt->endian, stmt->width)) {
            emit_byte_swap(out, target, width_bytes(stmt->width));
        }
        if (stmt->reg_name == NULL) {
            fprintf(out, "    mov [ebp-%zu], eax\n", slot_offset(stmt->slot));
        }
        break;
    }

    case STMT_VEC_PUSH:
        /* vec.push(value): append one scalar, growing inside the session. */
        emit_expr(out, &stmt->value, "ecx");
        fprintf(out, "    mov ebx, [ebp-%zu]\n", slot_offset(stmt->slot));
        emit_arena_ctx(out, stmt->base_slot, stmt->used_slot, stmt->capacity);
        fprintf(out, "    call ess_vec_push\n");
        break;

    case STMT_INDEX_SET:
        if (stmt->base_is_vec) {
            /* vec<T>[i] = x scales the index by element width. */
            emit_expr(out, &stmt->index, "edi");
            if (stmt->elem_size > 1) {
                fprintf(out, "    imul edi, %d\n", stmt->elem_size);
            }
            emit_expr(out, &stmt->value, "eax");
            fprintf(out, "    mov edx, [ebp-%zu]\n", slot_offset(stmt->slot));
            fprintf(out, "    mov edx, [edx]\n");      /* data pointer */
            fprintf(out, "    add edx, edi\n");
            if (stmt->elem_size == 2) {
                fprintf(out, "    mov [edx], ax\n");
            } else if (stmt->elem_size == 4) {
                fprintf(out, "    mov [edx], eax\n");
            } else if (stmt->elem_size == 8) {
                fprintf(out, "    mov [edx], eax\n");
            } else {
                fprintf(out, "    mov [edx], al\n");
            }
            break;
        }
        if (stmt->base_is_array) {
            fprintf(out, "    lea esi, [ebp-%zu]\n",
                    slot_offset(stmt->slot + stmt->block_slots - 1));
        } else if (stmt->reg_name != NULL) {
            fprintf(out, "    mov esi, %s\n", stmt->reg_name);
        } else {
            fprintf(out, "    mov esi, [ebp-%zu]\n", slot_offset(stmt->slot));
        }
        fprintf(out, "    push esi\n");
        emit_expr(out, &stmt->index, "edx");
        if (stmt->stride > 1) {
            fprintf(out, "    imul edx, %zu\n", stmt->stride);
        }
        fprintf(out, "    pop esi\n");
        fprintf(out, "    add esi, edx\n");
        if (stmt->field != NULL && stmt->field_offset > 0) {
            fprintf(out, "    add esi, %zu\n", stmt->field_offset);
        }
        fprintf(out, "    push esi\n");
        emit_expr(out, &stmt->value, "eax");
        fprintf(out, "    pop esi\n");
        emit_store_eax(out, stmt->elem_size, stmt->endian, stmt->width);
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
        for (i = 0; i < stmt->arg_count && i < 3; ++i) {
            emit_expr(out, &stmt->args[i], arg_regs[i]);
        }
        fprintf(out, "    call %s\n", helper);
        break;
    }

    case STMT_ASSERT:
        /* The analyzer lowers assert into if + sys_write + sys_exit. */
        break;

    case STMT_RET:
        emit_expr(out, &stmt->value, "eax");
        emit_session_cleanup_all(out);
        emit_epilogue(out);
        break;

    case STMT_BLOCK:
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    sub esp, %zu\n", stmt->stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    add esp, %zu\n", stmt->stack_bytes); /* scope exit */
        }
        break;

    case STMT_HIGH:
    case STMT_LOW:
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    sub esp, %zu\n", stmt->stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    add esp, %zu\n", stmt->stack_bytes); /* scope exit */
        }
        break;

    case STMT_SESSION:
        fprintf(out, "    sub esp, %zu\n", stmt->stack_bytes);
        fprintf(out, "    mov ebx, %u\n", (unsigned int)stmt->capacity);
        fprintf(out, "    call ess_arena_create\n");
        fprintf(out, "    mov [ebp-%zu], eax\n", slot_offset(stmt->base_slot));
        fprintf(out, "    mov dword [ebp-%zu], 0\n", slot_offset(stmt->used_slot));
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
        fprintf(out, "    mov dword [ebp-%zu], 0\n", slot_offset(stmt->base_slot));
        fprintf(out, "    mov dword [ebp-%zu], 0\n", slot_offset(stmt->used_slot));
        fprintf(out, "    add esp, %zu\n", stmt->stack_bytes);
        break;

    case STMT_ARENA:
        fprintf(out, "    sub esp, %zu\n", stmt->stack_bytes);
        fprintf(out, "    mov ebx, %u\n", (unsigned int)stmt->capacity);
        fprintf(out, "    call ess_arena_create\n");
        fprintf(out, "    mov [ebp-%zu], eax\n", slot_offset(stmt->base_slot));
        fprintf(out, "    mov dword [ebp-%zu], 0\n", slot_offset(stmt->used_slot));
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        /* Automatic cleanup injected immediately before the arena scope ends. */
        fprintf(out, "    mov ebx, [ebp-%zu]\n", slot_offset(stmt->base_slot));
        fprintf(out, "    mov ecx, %u\n", (unsigned int)stmt->capacity);
        fprintf(out, "    call ess_arena_destroy\n");
        fprintf(out, "    mov dword [ebp-%zu], 0\n", slot_offset(stmt->base_slot));
        fprintf(out, "    mov dword [ebp-%zu], 0\n", slot_offset(stmt->used_slot));
        fprintf(out, "    add esp, %zu\n", stmt->stack_bytes);
        break;

    case STMT_IF: {
        unsigned long id = ++label_counter;
        char otherwise[32];
        char end[32];
        snprintf(otherwise, sizeof(otherwise), ".if_else_%lu", id);
        snprintf(end, sizeof(end), ".if_end_%lu", id);
        emit_branch_false(out, &stmt->cond, stmt->else_count > 0 ? otherwise : end);
        if (stmt->then_stack_bytes > 0) {
            fprintf(out, "    sub esp, %zu\n", stmt->then_stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->then_stack_bytes > 0) {
            fprintf(out, "    add esp, %zu\n", stmt->then_stack_bytes);
        }
        if (stmt->else_count > 0) {
            fprintf(out, "    jmp %s\n", end);
            fprintf(out, "%s:\n", otherwise);
            if (stmt->else_stack_bytes > 0) {
                fprintf(out, "    sub esp, %zu\n", stmt->else_stack_bytes);
            }
            for (i = 0; i < stmt->else_count; ++i) {
                emit_stmt(out, &stmt->else_body[i]);
            }
            if (stmt->else_stack_bytes > 0) {
                fprintf(out, "    add esp, %zu\n", stmt->else_stack_bytes);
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
            fprintf(out, "    sub esp, %zu\n", stmt->stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    add esp, %zu\n", stmt->stack_bytes);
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
        emit_expr(out, &stmt->cond, "eax");
        for (i = 0; i < stmt->case_count; ++i) {
            if (stmt->cases[i].is_default) {
                default_index = (int)i;
                continue;
            }
            fprintf(out, "    cmp eax, %u\n",
                    (unsigned int)stmt->cases[i].value);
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
                fprintf(out, "    sub esp, %zu\n", stmt->cases[i].stack_bytes);
            }
            {
                size_t s;
                for (s = 0; s < stmt->cases[i].body_count; ++s) {
                    emit_stmt(out, &stmt->cases[i].body[s]);
                }
            }
            if (stmt->cases[i].stack_bytes > 0) {
                fprintf(out, "    add esp, %zu\n", stmt->cases[i].stack_bytes);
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
    size_t i;

    fprintf(out, "%s:\n", function->name);
    fprintf(out, "    push ebp\n");
    fprintf(out, "    mov ebp, esp\n");
    if (function->stack_bytes > 0) {
        fprintf(out, "    sub esp, %zu\n", function->stack_bytes);
    }
    /* Materialize stack-passed parameters into their analyzer slots. */
    for (i = 0; i < function->param_count; ++i) {
        fprintf(out, "    mov eax, [ebp+%zu]\n", 8 + i * 4);
        fprintf(out, "    mov [ebp-%zu], eax\n", slot_offset(i));
    }
    for (i = 0; i < function->body_count; ++i) {
        emit_stmt(out, &function->body[i]);
    }
    fprintf(out, "    mov eax, 0\n");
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

/* The 32-bit backend uses one 32-bit register per value and a static arena;
 * it rejects constructs whose value model requires 64-bit registers or the
 * session-backed str/vec runtime. */
static int check_expr_supported(const Expr *expr, char *err, size_t err_size)
{
    size_t i;

    if (expr == NULL) {
        return 1;
    }
    if (expr->type == TYPE_STR || expr->type == TYPE_VEC ||
        (expr->kind == EXPR_BINARY && expr->str_concat)) {
        snprintf(err, err_size, "str and vec<T> are not supported by x86_32");
        return 0;
    }
    if (expr->kind == EXPR_INDEX || expr->kind == EXPR_ALLOC ||
        expr->kind == EXPR_BINARY || expr->kind == EXPR_BITPACK) {
        if (expr->elem_size == 8 ||
            (expr->width > 32 && endian_needs_swap(expr->endian, expr->width))) {
            snprintf(err, err_size, "64-bit value is not supported by x86_32");
            return 0;
        }
    }
    if (expr->layout != NULL) {
        for (i = 0; i < expr->layout->field_count; ++i) {
            if (expr->layout->fields[i].width > 32) {
                snprintf(err, err_size, "bitstruct field wider than 32 bits is not supported by x86_32");
                return 0;
            }
        }
    }
    if (!check_expr_supported(expr->sub, err, err_size) ||
        !check_expr_supported(expr->right, err, err_size)) {
        return 0;
    }
    for (i = 0; i < expr->item_count; ++i) {
        if (!check_expr_supported(expr->items[i], err, err_size)) return 0;
    }
    for (i = 0; i < expr->arg_count; ++i) {
        if (!check_expr_supported(expr->args[i], err, err_size)) return 0;
    }
    return 1;
}

static int check_stmt_supported(const Stmt *stmt, char *err, size_t err_size)
{
    size_t i;

    if (stmt == NULL) {
        return 1;
    }
    if (stmt->type == TYPE_STR || stmt->type == TYPE_VEC ||
        stmt->kind == STMT_VEC_PUSH) {
        snprintf(err, err_size, "str and vec<T> are not supported by x86_32");
        return 0;
    }
    if ((stmt->elem_size == 8 && stmt->kind == STMT_INDEX_SET) ||
        (stmt->width > 32 && endian_needs_swap(stmt->endian, stmt->width))) {
        snprintf(err, err_size, "64-bit value is not supported by x86_32");
        return 0;
    }
    if (!check_expr_supported(&stmt->value, err, err_size) ||
        !check_expr_supported(&stmt->index, err, err_size) ||
        !check_expr_supported(&stmt->cond, err, err_size)) {
        return 0;
    }
    for (i = 0; i < stmt->arg_count; ++i) {
        if (!check_expr_supported(&stmt->args[i], err, err_size)) return 0;
    }
    for (i = 0; i < stmt->body_count; ++i) {
        if (!check_stmt_supported(&stmt->body[i], err, err_size)) return 0;
    }
    for (i = 0; i < stmt->else_count; ++i) {
        if (!check_stmt_supported(&stmt->else_body[i], err, err_size)) return 0;
    }
    return 1;
}

int codegen_x86_32(FILE *out, const Program *program, char *err, size_t err_size)
{
    size_t i;

    size_t f;

    for (f = 0; f < program->function_count; ++f) {
        for (i = 0; i < program->functions[f].body_count; ++i) {
            if (!check_stmt_supported(&program->functions[f].body[i], err, err_size)) {
                return 0;
            }
        }
    }

    label_counter = 0;
    session_runtime_depth = 0;
    fprintf(out, "; Generated by essc -- E// x86-32 backend\n");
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
