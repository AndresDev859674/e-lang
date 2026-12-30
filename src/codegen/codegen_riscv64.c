#include "codegen_riscv64.h"

#include "common.h"
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* RV64 value model: a0 is the accumulator and return value, a1-a3 carry call
 * arguments, t0-t3 are scratch, s0 is the frame pointer, and slots live at
 * -8*(slot+1)(s0). Byte order swaps use a shift/mask loop; RV64 has no rev. */

static unsigned long label_counter;

static int endian_needs_swap(int endian, int width)
{
    return endian == ENDIAN_BIG && width > 8;
}

static size_t slot_offset(size_t slot)
{
    return 8 * (slot + 1);
}

static int check_expr(const Expr *expr, char *err, size_t err_size);
static int check_stmt(const Stmt *stmt, char *err, size_t err_size);
static void emit_expr(FILE *out, const Expr *expr, const char *reg);

static void emit_byte_swap(FILE *out, const char *reg, int bytes);

static int expr_is_aggregate(const Expr *expr)
{
    return expr->array_count > 0 || expr->type == TYPE_STRUCT;
}

/* Aggregate address into t1, then copied to dest. */
static void emit_aggregate_addr(FILE *out, const Expr *expr, const char *dest)
{
    if (expr->kind == EXPR_IDENT) {
        if (expr->reg_name != NULL) {
            fprintf(out, "    mv t1, %s\n", expr->reg_name);
        } else {
            fprintf(out, "    addi t1, s0, -%zu\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
        }
    } else if (expr->kind == EXPR_INDEX) {
        if (expr->reg_name != NULL) {
            fprintf(out, "    mv t1, %s\n", expr->reg_name);
        } else if (expr->base_is_array) {
            fprintf(out, "    addi t1, s0, -%zu\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
        } else {
            fprintf(out, "    ld t1, -%zu(s0)\n", slot_offset(expr->slot));
        }
        fprintf(out, "    addi sp, sp, -8\n");
        fprintf(out, "    sd t1, 0(sp)\n");
        emit_expr(out, expr->sub, "t0");
        if (expr->stride > 1) {
            fprintf(out, "    li t2, %zu\n", expr->stride);
            fprintf(out, "    mul t0, t0, t2\n");
        }
        fprintf(out, "    ld t1, 0(sp)\n");
        fprintf(out, "    addi sp, sp, 8\n");
        fprintf(out, "    add t1, t1, t0\n");
    } else if (expr->kind == EXPR_FIELD) {
        if (expr->sub != NULL) {
            if (expr->reg_name != NULL) {
                fprintf(out, "    mv t1, %s\n", expr->reg_name);
            } else if (expr->base_is_array) {
                fprintf(out, "    addi t1, s0, -%zu\n",
                        slot_offset(expr->slot + expr->block_slots - 1));
            } else {
                fprintf(out, "    ld t1, -%zu(s0)\n", slot_offset(expr->slot));
            }
            fprintf(out, "    addi sp, sp, -8\n");
            fprintf(out, "    sd t1, 0(sp)\n");
            emit_expr(out, expr->sub, "t0");
            if (expr->stride > 1) {
                fprintf(out, "    li t2, %zu\n", expr->stride);
                fprintf(out, "    mul t0, t0, t2\n");
            }
            fprintf(out, "    ld t1, 0(sp)\n");
            fprintf(out, "    addi sp, sp, 8\n");
            fprintf(out, "    add t1, t1, t0\n");
        } else if (expr->base_is_ptr) {
            if (expr->reg_name != NULL) {
                fprintf(out, "    mv t1, %s\n", expr->reg_name);
            } else {
                fprintf(out, "    ld t1, -%zu(s0)\n", slot_offset(expr->slot));
            }
        } else {
            fprintf(out, "    addi t1, s0, -%zu\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
        }
        if (expr->field_offset > 0) {
            fprintf(out, "    addi t1, t1, %zu\n", expr->field_offset);
        }
    }
    if (strcmp(dest, "t1") != 0) {
        fprintf(out, "    mv %s, t1\n", dest);
    }
}

static void emit_load_addr(FILE *out, const char *reg, int bytes,
                           int endian, int width)
{
    const char *dst = strcmp(reg, "t1") == 0 ? "a0" : reg;

    if (bytes == 1) {
        fprintf(out, "    lbu %s, 0(t1)\n", dst);
    } else if (bytes == 2) {
        fprintf(out, "    lhu %s, 0(t1)\n", dst);
    } else if (bytes == 4) {
        fprintf(out, "    lwu %s, 0(t1)\n", dst);
    } else {
        fprintf(out, "    ld %s, 0(t1)\n", dst);
    }
    if (endian_needs_swap(endian, width)) {
        emit_byte_swap(out, dst, bytes);
    }
    if (strcmp(dst, reg) != 0) {
        fprintf(out, "    mv %s, %s\n", reg, dst);
    }
}

static void emit_store_a0(FILE *out, int bytes, int endian, int width)
{
    if (endian_needs_swap(endian, width)) {
        /* The swap helper uses t1 as scratch; preserve the store address. */
        fprintf(out, "    addi sp, sp, -8\n");
        fprintf(out, "    sd t1, 0(sp)\n");
        emit_byte_swap(out, "a0", bytes);
        fprintf(out, "    ld t1, 0(sp)\n");
        fprintf(out, "    addi sp, sp, 8\n");
    }
    if (bytes == 1) {
        fprintf(out, "    sb a0, 0(t1)\n");
    } else if (bytes == 2) {
        fprintf(out, "    sh a0, 0(t1)\n");
    } else if (bytes == 4) {
        fprintf(out, "    sw a0, 0(t1)\n");
    } else {
        fprintf(out, "    sd a0, 0(t1)\n");
    }
}

/* E//-to-E// call sequence for user-defined functions. Arguments are
 * evaluated left to right into a 16-byte-aligned outgoing area; a0-a7 carry
 * the first eight (RISC-V ABI) and the rest stay on the stack. */
static void emit_user_call(FILE *out, const char *name, Expr *const *args,
                           size_t arg_count)
{
    size_t frame = ((arg_count * 8 + 15) / 16) * 16;
    size_t i;

    if (frame > 0) {
        fprintf(out, "    addi sp, sp, -%zu\n", frame);
    }
    for (i = 0; i < arg_count; ++i) {
        emit_expr(out, args[i], "a0");
        fprintf(out, "    sd a0, %zu(sp)\n", i * 8);
    }
    for (i = 0; i < arg_count && i < 8; ++i) {
        fprintf(out, "    ld a%zu, %zu(sp)\n", i, i * 8);
    }
    for (i = 8; i < arg_count; ++i) {
        fprintf(out, "    ld t0, %zu(sp)\n", i * 8);
        fprintf(out, "    sd t0, %zu(sp)\n", (i - 8) * 8);
    }
    fprintf(out, "    call %s\n", name);
    if (frame > 0) {
        fprintf(out, "    addi sp, sp, %zu\n", frame);
    }
}

static int check_expr(const Expr *expr, char *err, size_t err_size)
{
    size_t i;

    if (expr == NULL) {
        return 1;
    }
    if (expr->type == TYPE_STR || expr->type == TYPE_VEC ||
        (expr->kind == EXPR_BINARY && expr->str_concat) ||
        (expr->kind == EXPR_FIELD && expr->field_is_meta) ||
        (expr->elem_size > 8 && expr->struct_def == NULL &&
         (expr->kind == EXPR_INDEX || expr->kind == EXPR_ALLOC ||
          expr->kind == EXPR_BINARY || expr->kind == EXPR_BITPACK))) {
        snprintf(err, err_size, "str, vec<T> and .ptr/.len are not supported by riscv64");
        return 0;
    }
    if (!check_expr(expr->sub, err, err_size) ||
        !check_expr(expr->right, err, err_size)) {
        return 0;
    }
    for (i = 0; i < expr->item_count; ++i) {
        if (!check_expr(expr->items[i], err, err_size)) return 0;
    }
    for (i = 0; i < expr->arg_count; ++i) {
        if (!check_expr(expr->args[i], err, err_size)) return 0;
    }
    return 1;
}

static int check_stmt(const Stmt *stmt, char *err, size_t err_size)
{
    size_t i;

    if (stmt == NULL) {
        return 1;
    }
    if (stmt->type == TYPE_STR || stmt->type == TYPE_VEC ||
        stmt->kind == STMT_VEC_PUSH ||
        ((stmt->kind == STMT_INDEX_SET ||
          (stmt->kind == STMT_ASSIGN && stmt->field != NULL)) &&
         stmt->elem_size > 8 && stmt->struct_def == NULL)) {
        snprintf(err, err_size, "high-level construct is not supported by riscv64");
        return 0;
    }
    if (!check_expr(&stmt->value, err, err_size) ||
        !check_expr(&stmt->index, err, err_size) ||
        !check_expr(&stmt->cond, err, err_size)) {
        return 0;
    }
    for (i = 0; i < stmt->arg_count; ++i) {
        if (!check_expr(&stmt->args[i], err, err_size)) return 0;
    }
    for (i = 0; i < stmt->body_count; ++i) {
        if (!check_stmt(&stmt->body[i], err, err_size)) return 0;
    }
    for (i = 0; i < stmt->else_count; ++i) {
        if (!check_stmt(&stmt->else_body[i], err, err_size)) return 0;
    }
    return 1;
}

static void emit_byte_swap(FILE *out, const char *reg, int bytes)
{
    unsigned long id = ++label_counter;
    char start[32];
    char end[32];

    snprintf(start, sizeof(start), ".Lswap_%lu", id);
    snprintf(end, sizeof(end), ".Lswap_end_%lu", id);
    if (strcmp(reg, "a0") != 0) {
        fprintf(out, "    mv a0, %s\n", reg);
    }
    fprintf(out, "    mv t1, a0\n");
    fprintf(out, "    li a0, 0\n");
    fprintf(out, "    li t2, 0\n");
    fprintf(out, "%s:\n", start);
    fprintf(out, "    andi t0, t1, 0xFF\n");
    fprintf(out, "    slli a0, a0, 8\n");
    fprintf(out, "    or a0, a0, t0\n");
    fprintf(out, "    srli t1, t1, 8\n");
    fprintf(out, "    addi t2, t2, 1\n");
    fprintf(out, "    li t3, %d\n", bytes);
    fprintf(out, "    blt t2, t3, %s\n", start);
    fprintf(out, "%s:\n", end);
    if (strcmp(reg, "a0") != 0) {
        fprintf(out, "    mv %s, a0\n", reg);
    }
}

static void emit_load(FILE *out, const Expr *expr, const char *reg)
{
    if (expr->reg_name != NULL) {
        if (strcmp(reg, expr->reg_name) != 0) {
            fprintf(out, "    mv %s, %s\n", reg, expr->reg_name);
        }
    } else {
        fprintf(out, "    ld %s, -%zu(s0)\n", reg, slot_offset(expr->slot));
    }
    if (expr->type != TYPE_PTR &&
        endian_needs_swap(expr->endian, expr->width)) {
        int bytes = expr->width <= 8 ? 1
                  : (expr->width <= 16 ? 2
                  : (expr->width <= 32 ? 4 : 8));
        emit_byte_swap(out, reg, bytes);
    }
}

static void emit_expr(FILE *out, const Expr *expr, const char *reg)
{
    switch (expr->kind) {
    case EXPR_INT:
        fprintf(out, "    li a0, %lld\n", expr->int_value);
        if (strcmp(reg, "a0") != 0) {
            fprintf(out, "    mv %s, a0\n", reg);
        }
        break;

    case EXPR_STRING:
        fprintf(out, "    lla a0, str_%zu\n", expr->string_index);
        if (strcmp(reg, "a0") != 0) {
            fprintf(out, "    mv %s, a0\n", reg);
        }
        break;

    case EXPR_IDENT:
        if (expr_is_aggregate(expr)) {
            emit_aggregate_addr(out, expr, reg);
            break;
        }
        emit_load(out, expr, reg);
        break;

    case EXPR_MOVE:
        emit_load(out, expr, reg);
        break;

    case EXPR_INDEX:
        emit_aggregate_addr(out, expr, "t1");
        if (expr->type == TYPE_STRUCT) {
            if (strcmp(reg, "t1") != 0) {
                fprintf(out, "    mv %s, t1\n", reg);
            }
        } else {
            emit_load_addr(out, reg, expr->elem_size, expr->endian,
                           expr->elem_size * 8);
        }
        break;

    case EXPR_ALLOC:
        emit_expr(out, expr->sub, "t0");       /* requested size */
        fprintf(out, "    bltz t0, __ess_arena_overflow\n");
        fprintf(out, "    ld t1, -%zu(s0)\n", slot_offset(expr->used_slot));
        fprintf(out, "    ld t2, -%zu(s0)\n", slot_offset(expr->base_slot));
        fprintf(out, "    li t3, %lld\n", expr->capacity);
        fprintf(out, "    sub t3, t3, t1\n");
        fprintf(out, "    bltz t3, __ess_arena_overflow\n");
        fprintf(out, "    bgt t0, t3, __ess_arena_overflow\n");
        fprintf(out, "    add a0, t2, t1\n");
        fprintf(out, "    add t1, t1, t0\n");
        fprintf(out, "    sd t1, -%zu(s0)\n", slot_offset(expr->used_slot));
        if (strcmp(reg, "a0") != 0) {
            fprintf(out, "    mv %s, a0\n", reg);
        }
        break;

    case EXPR_BINARY:
        emit_expr(out, expr->sub, "a0");
        fprintf(out, "    addi sp, sp, -8\n");
        fprintf(out, "    sd a0, 0(sp)\n");
        emit_expr(out, expr->right, "a0");
        fprintf(out, "    mv t0, a0\n");
        fprintf(out, "    ld a0, 0(sp)\n");
        fprintf(out, "    addi sp, sp, 8\n");
        if (expr->op == BINOP_ADD) {
            fprintf(out, "    add a0, a0, t0\n");
        } else if (expr->op == BINOP_SUB) {
            fprintf(out, "    sub a0, a0, t0\n");
        } else if (expr->op == BINOP_MUL) {
            fprintf(out, "    mul a0, a0, t0\n");
        } else if (expr->op == BINOP_DIV) {
            fprintf(out, "    div a0, a0, t0\n");
        } else if (expr->op == BINOP_MOD) {
            fprintf(out, "    rem a0, a0, t0\n");
        } else if (expr->op == BINOP_SHL) {
            fprintf(out, "    sll a0, a0, t0\n");
        } else if (expr->op == BINOP_SHR) {
            fprintf(out, "    srl a0, a0, t0\n");
        } else if (expr->op == BINOP_AND) {
            fprintf(out, "    and a0, a0, t0\n");
        } else if (expr->op == BINOP_OR) {
            fprintf(out, "    or a0, a0, t0\n");
        } else if (expr->op == BINOP_XOR) {
            fprintf(out, "    xor a0, a0, t0\n");
        } else if (expr->op == BINOP_EQ) {
            fprintf(out, "    xor a0, a0, t0\n");
            fprintf(out, "    seqz a0, a0\n");
        } else if (expr->op == BINOP_NE) {
            fprintf(out, "    xor a0, a0, t0\n");
            fprintf(out, "    snez a0, a0\n");
        } else if (expr->op == BINOP_LT) {
            fprintf(out, "    slt a0, a0, t0\n");
        } else if (expr->op == BINOP_LE) {
            fprintf(out, "    slt t1, t0, a0\n");
            fprintf(out, "    xori a0, t1, 1\n");
        } else if (expr->op == BINOP_GT) {
            fprintf(out, "    slt a0, t0, a0\n");
        } else if (expr->op == BINOP_GE) {
            fprintf(out, "    slt t1, a0, t0\n");
            fprintf(out, "    xori a0, t1, 1\n");
        }
        if (strcmp(reg, "a0") != 0) {
            fprintf(out, "    mv %s, a0\n", reg);
        }
        break;

    case EXPR_UNARY:
        emit_expr(out, expr->sub, "a0");
        if (expr->op == UNOP_NEG) {
            fprintf(out, "    sub a0, zero, a0\n");
        } else if (expr->op == UNOP_NOT) {
            fprintf(out, "    seqz a0, a0\n");
        } else {
            fprintf(out, "    not a0, a0\n");
        }
        if (strcmp(reg, "a0") != 0) {
            fprintf(out, "    mv %s, a0\n", reg);
        }
        break;

    case EXPR_CALL:
        emit_user_call(out, expr->name, expr->args, expr->arg_count);
        if (strcmp(reg, "a0") != 0) {
            fprintf(out, "    mv %s, a0\n", reg);
        }
        break;

    case EXPR_STRUCT_LIT:
    case EXPR_ARRAY_LIT:
        /* Aggregate literals are flattened into STMT_LET initializers. */
        break;

    case EXPR_SIZEOF:
        fprintf(out, "    li a0, %zu\n", expr->type_size);
        if (strcmp(reg, "a0") != 0) {
            fprintf(out, "    mv %s, a0\n", reg);
        }
        break;

    case EXPR_BITPACK: {
        const BitStruct *layout = expr->layout;
        size_t value_index = 0;
        size_t cursor = 0;
        size_t i;
        int big = expr->endian == ENDIAN_BIG;

        fprintf(out, "    li a0, 0\n");
        if (layout == NULL) {
            break;
        }
        for (i = 0; i < layout->field_count; ++i) {
            const BitField *field = &layout->fields[i];
            size_t shift;

            if (field->is_pad) {
                cursor += (size_t)field->width;
                continue;
            }
            if (value_index >= expr->item_count) {
                break;
            }
            shift = big ? (size_t)layout->total_bits - cursor - (size_t)field->width
                        : cursor;
            fprintf(out, "    addi sp, sp, -8\n");
            fprintf(out, "    sd a0, 0(sp)\n");
            emit_expr(out, expr->items[value_index], "t0");
            fprintf(out, "    li t1, %lld\n",
                    field->width >= 64 ? -1LL
                    : (long long)((1ULL << field->width) - 1ULL));
            fprintf(out, "    and t0, t0, t1\n");
            if (shift > 0) {
                fprintf(out, "    slli t0, t0, %zu\n", shift);
            }
            fprintf(out, "    ld a0, 0(sp)\n");
            fprintf(out, "    addi sp, sp, 8\n");
            fprintf(out, "    or a0, a0, t0\n");
            cursor += (size_t)field->width;
            ++value_index;
        }
        if (strcmp(reg, "a0") != 0) {
            fprintf(out, "    mv %s, a0\n", reg);
        }
        break;
    }

    case EXPR_FIELD:
        if (expr->field_is_meta) {
            fprintf(out, "    ld a0, -%zu(s0)\n", slot_offset(expr->slot));
            fprintf(out, "    ld a0, 0(a0)\n");
            if (strcmp(reg, "a0") != 0) {
                fprintf(out, "    mv %s, a0\n", reg);
            }
            break;
        }
        emit_aggregate_addr(out, expr, "t1");
        if (expr->type == TYPE_STRUCT || expr->array_count > 0) {
            if (strcmp(reg, "t1") != 0) {
                fprintf(out, "    mv %s, t1\n", reg);
            }
        } else {
            emit_load_addr(out, reg, (int)expr->elem_size, expr->endian,
                           expr->width);
        }
        break;

    case EXPR_BUILTIN: {
        static const char *const regs[] = { "a0", "a1", "a2", "a3" };
        const char *helper = NULL;
        size_t i;

        if (strcmp(expr->name, "argc") == 0 ||
            strcmp(expr->name, "argv") == 0 ||
            strcmp(expr->name, "rdtsc") == 0) {
            fprintf(out, "    li a0, 0\n");
            break;
        }
        if (strcmp(expr->name, "sys_open") == 0) helper = "ess_sys_open";
        else if (strcmp(expr->name, "sys_read") == 0) helper = "ess_sys_read";
        else if (strcmp(expr->name, "sys_close") == 0) helper = "ess_sys_close";
        else if (strcmp(expr->name, "sys_run") == 0) helper = "ess_sys_run";
        else if (strcmp(expr->name, "sys_socket") == 0) helper = "ess_sys_socket";
        else if (strcmp(expr->name, "sys_bind") == 0) helper = "ess_sys_bind";
        else if (strcmp(expr->name, "sys_listen") == 0) helper = "ess_sys_listen";
        else if (strcmp(expr->name, "sys_accept") == 0) helper = "ess_sys_accept";
        else if (strcmp(expr->name, "sys_setsockopt") == 0) helper = "ess_sys_setsockopt";

        for (i = 0; i < expr->arg_count && i < 4; ++i) {
            emit_expr(out, expr->args[i], regs[i]);
        }
        if (helper != NULL) {
            fprintf(out, "    call %s\n", helper);
        } else {
            fprintf(out, "    li a0, -1\n");
        }
        if (strcmp(reg, "a0") != 0) {
            fprintf(out, "    mv %s, a0\n", reg);
        }
        break;
    }
    }
}

static void emit_epilogue(FILE *out)
{
    fprintf(out, "    mv sp, s0\n");
    fprintf(out, "    ld s0, 0(sp)\n");
    fprintf(out, "    ld ra, 8(sp)\n");
    fprintf(out, "    addi sp, sp, 16\n");
    fprintf(out, "    ret\n");
}

static void emit_branch_false(FILE *out, const Expr *cond, const char *label)
{
    if (cond->kind == EXPR_BINARY &&
        (cond->op == BINOP_EQ || cond->op == BINOP_NE ||
         cond->op == BINOP_LT || cond->op == BINOP_LE ||
         cond->op == BINOP_GT || cond->op == BINOP_GE)) {
        const char *jump = "beq";
        switch (cond->op) {
        case BINOP_EQ: jump = "bne"; break;
        case BINOP_NE: jump = "beq"; break;
        case BINOP_LT: jump = "bge"; break;
        case BINOP_LE: jump = "bgt"; break;
        case BINOP_GT: jump = "ble"; break;
        case BINOP_GE: jump = "blt"; break;
        default: break;
        }
        emit_expr(out, cond->sub, "a0");
        fprintf(out, "    addi sp, sp, -8\n");
        fprintf(out, "    sd a0, 0(sp)\n");
        emit_expr(out, cond->right, "a0");
        fprintf(out, "    mv t0, a0\n");
        fprintf(out, "    ld a0, 0(sp)\n");
        fprintf(out, "    addi sp, sp, 8\n");
        fprintf(out, "    %s a0, t0, %s\n", jump, label);
    } else {
        emit_expr(out, cond, "a0");
        fprintf(out, "    beqz a0, %s\n", label);
    }
}

static void emit_stmt(FILE *out, const Stmt *stmt)
{
    size_t i;

    switch (stmt->kind) {
    case STMT_LET:
        if (!stmt->initialized &&
            (stmt->array_count > 0 || stmt->type == TYPE_STRUCT)) {
            size_t k;
            for (k = 0; k < stmt->block_slots; ++k) {
                fprintf(out, "    sd zero, -%zu(s0)\n",
                        slot_offset(stmt->slot + stmt->block_slots - k - 1));
            }
            for (k = 0; k < stmt->init_count; ++k) {
                fprintf(out, "    addi t1, s0, -%zu\n",
                        slot_offset(stmt->slot + stmt->block_slots - 1));
                if (stmt->inits[k].offset > 0) {
                    fprintf(out, "    addi t1, t1, %zu\n", stmt->inits[k].offset);
                }
                fprintf(out, "    addi sp, sp, -8\n");
                fprintf(out, "    sd t1, 0(sp)\n");
                emit_expr(out, stmt->inits[k].value, "a0");
                fprintf(out, "    ld t1, 0(sp)\n");
                fprintf(out, "    addi sp, sp, 8\n");
                emit_store_a0(out, stmt->inits[k].elem_size,
                              stmt->inits[k].endian, stmt->inits[k].width);
            }
            break;
        }
        emit_expr(out, &stmt->value, "a0");
        if (stmt->type != TYPE_PTR &&
            endian_needs_swap(stmt->endian, stmt->width)) {
            int bytes = stmt->width <= 8 ? 1
                      : (stmt->width <= 16 ? 2
                      : (stmt->width <= 32 ? 4 : 8));
            emit_byte_swap(out, "a0", bytes);
        }
        if (stmt->reg_name != NULL) {
            if (strcmp(stmt->reg_name, "a0") != 0) {
                fprintf(out, "    mv %s, a0\n", stmt->reg_name);
            }
        } else {
            fprintf(out, "    sd a0, -%zu(s0)\n", slot_offset(stmt->slot));
        }
        break;

    case STMT_ASSIGN:
        if (stmt->field != NULL) {
            if (stmt->base_is_ptr) {
                if (stmt->reg_name != NULL) {
                    fprintf(out, "    mv t1, %s\n", stmt->reg_name);
                } else {
                    fprintf(out, "    ld t1, -%zu(s0)\n", slot_offset(stmt->slot));
                }
            } else {
                fprintf(out, "    addi t1, s0, -%zu\n",
                        slot_offset(stmt->slot + stmt->block_slots - 1));
            }
            if (stmt->field_offset > 0) {
                fprintf(out, "    addi t1, t1, %zu\n", stmt->field_offset);
            }
            fprintf(out, "    addi sp, sp, -8\n");
            fprintf(out, "    sd t1, 0(sp)\n");
            emit_expr(out, &stmt->value, "a0");
            fprintf(out, "    ld t1, 0(sp)\n");
            fprintf(out, "    addi sp, sp, 8\n");
            emit_store_a0(out, stmt->elem_size, stmt->endian, stmt->width);
            break;
        }
        emit_expr(out, &stmt->value, "a0");
        if (stmt->type != TYPE_PTR &&
            endian_needs_swap(stmt->endian, stmt->width)) {
            int bytes = stmt->width <= 8 ? 1
                      : (stmt->width <= 16 ? 2
                      : (stmt->width <= 32 ? 4 : 8));
            emit_byte_swap(out, "a0", bytes);
        }
        if (stmt->reg_name != NULL) {
            if (strcmp(stmt->reg_name, "a0") != 0) {
                fprintf(out, "    mv %s, a0\n", stmt->reg_name);
            }
        } else {
            fprintf(out, "    sd a0, -%zu(s0)\n", slot_offset(stmt->slot));
        }
        break;

    case STMT_REG:
        emit_expr(out, &stmt->value, "a0");
        if (strcmp(stmt->reg_name, "a0") != 0) {
            fprintf(out, "    mv %s, a0\n", stmt->reg_name);
        }
        break;

    case STMT_VEC_PUSH:
        /* Rejected by validation: no session runtime on bare-metal targets. */
        break;

    case STMT_INDEX_SET:
        if (stmt->base_is_array) {
            fprintf(out, "    addi t1, s0, -%zu\n",
                    slot_offset(stmt->slot + stmt->block_slots - 1));
        } else if (stmt->reg_name != NULL) {
            fprintf(out, "    mv t1, %s\n", stmt->reg_name);
        } else {
            fprintf(out, "    ld t1, -%zu(s0)\n", slot_offset(stmt->slot));
        }
        fprintf(out, "    addi sp, sp, -8\n");
        fprintf(out, "    sd t1, 0(sp)\n");
        emit_expr(out, &stmt->index, "t0");
        if (stmt->stride > 1) {
            fprintf(out, "    li t2, %zu\n", stmt->stride);
            fprintf(out, "    mul t0, t0, t2\n");
        }
        fprintf(out, "    ld t1, 0(sp)\n");
        fprintf(out, "    addi sp, sp, 8\n");
        fprintf(out, "    add t1, t1, t0\n");
        if (stmt->field != NULL && stmt->field_offset > 0) {
            fprintf(out, "    addi t1, t1, %zu\n", stmt->field_offset);
        }
        fprintf(out, "    addi sp, sp, -8\n");
        fprintf(out, "    sd t1, 0(sp)\n");
        emit_expr(out, &stmt->value, "a0");
        fprintf(out, "    ld t1, 0(sp)\n");
        fprintf(out, "    addi sp, sp, 8\n");
        emit_store_a0(out, stmt->elem_size, stmt->endian, stmt->width);
        break;

    case STMT_RAW:
        for (i = 0; i < stmt->byte_count; ++i) {
            fprintf(out, "    .byte 0x%02X\n",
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
        static const char *const regs[] = { "a0", "a1", "a2" };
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
            fprintf(out, "    /* send_buffer consumed ownership */\n");
            break;
        }
        if (strcmp(stmt->name, "sys_open") == 0) helper = "ess_sys_open";
        else if (strcmp(stmt->name, "sys_read") == 0) helper = "ess_sys_read";
        else if (strcmp(stmt->name, "sys_close") == 0) helper = "ess_sys_close";
        else if (strcmp(stmt->name, "sys_run") == 0) helper = "ess_sys_run";
        else if (strcmp(stmt->name, "sys_exit") == 0) helper = "ess_exit";
        for (i = 0; i < stmt->arg_count && i < 3; ++i) {
            emit_expr(out, &stmt->args[i], regs[i]);
        }
        fprintf(out, "    call %s\n", helper);
        break;
    }

    case STMT_ASSERT:
        /* The analyzer lowers assert into if + sys_write + sys_exit. */
        break;

    case STMT_RET:
        emit_expr(out, &stmt->value, "a0");
        emit_epilogue(out);
        break;

    case STMT_BLOCK:
    case STMT_HIGH:
    case STMT_LOW:
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    addi sp, sp, -%zu\n", stmt->stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    addi sp, sp, %zu\n", stmt->stack_bytes);
        }
        break;

    case STMT_SESSION:
    case STMT_ARENA:
        fprintf(out, "    addi sp, sp, -%zu\n", stmt->stack_bytes);
        fprintf(out, "    li a0, %lld\n", stmt->capacity);
        fprintf(out, "    call ess_arena_create\n");
        fprintf(out, "    sd a0, -%zu(s0)\n", slot_offset(stmt->base_slot));
        fprintf(out, "    sd zero, -%zu(s0)\n", slot_offset(stmt->used_slot));
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        fprintf(out, "    ld a0, -%zu(s0)\n", slot_offset(stmt->base_slot));
        fprintf(out, "    call ess_arena_destroy\n");
        fprintf(out, "    sd zero, -%zu(s0)\n", slot_offset(stmt->base_slot));
        fprintf(out, "    sd zero, -%zu(s0)\n", slot_offset(stmt->used_slot));
        fprintf(out, "    addi sp, sp, %zu\n", stmt->stack_bytes);
        break;

    case STMT_IF: {
        unsigned long id = ++label_counter;
        char otherwise[32];
        char end[32];
        snprintf(otherwise, sizeof(otherwise), ".Lif_else_%lu", id);
        snprintf(end, sizeof(end), ".Lif_end_%lu", id);
        emit_branch_false(out, &stmt->cond, stmt->else_count > 0 ? otherwise : end);
        if (stmt->then_stack_bytes > 0) {
            fprintf(out, "    addi sp, sp, -%zu\n", stmt->then_stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->then_stack_bytes > 0) {
            fprintf(out, "    addi sp, sp, %zu\n", stmt->then_stack_bytes);
        }
        if (stmt->else_count > 0) {
            fprintf(out, "    j %s\n", end);
            fprintf(out, "%s:\n", otherwise);
            for (i = 0; i < stmt->else_count; ++i) {
                emit_stmt(out, &stmt->else_body[i]);
            }
        }
        fprintf(out, "%s:\n", end);
        break;
    }

    case STMT_WHILE: {
        unsigned long id = ++label_counter;
        char start[32];
        char end[32];
        snprintf(start, sizeof(start), ".Lwhile_%lu", id);
        snprintf(end, sizeof(end), ".Lwhile_end_%lu", id);
        fprintf(out, "%s:\n", start);
        emit_branch_false(out, &stmt->cond, end);
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        fprintf(out, "    j %s\n", start);
        fprintf(out, "%s:\n", end);
        break;
    }

    case STMT_SWITCH: {
        unsigned long id = ++label_counter;
        char end[32];
        int default_index = -1;
        snprintf(end, sizeof(end), ".Lswitch_end_%lu", id);
        emit_expr(out, &stmt->cond, "a0");
        for (i = 0; i < stmt->case_count; ++i) {
            if (stmt->cases[i].is_default) {
                default_index = (int)i;
                continue;
            }
            fprintf(out, "    li t0, %lld\n", stmt->cases[i].value);
            fprintf(out, "    beq a0, t0, .Lswitch_case_%lu_%zu\n", id, i);
        }
        if (default_index >= 0) {
            fprintf(out, "    j .Lswitch_default_%lu\n", id);
        } else {
            fprintf(out, "    j %s\n", end);
        }
        for (i = 0; i < stmt->case_count; ++i) {
            if (stmt->cases[i].is_default) {
                fprintf(out, ".Lswitch_default_%lu:\n", id);
            } else {
                fprintf(out, ".Lswitch_case_%lu_%zu:\n", id, i);
            }
            if (stmt->cases[i].stack_bytes > 0) {
                fprintf(out, "    addi sp, sp, -%zu\n",
                        stmt->cases[i].stack_bytes);
            }
            {
                size_t s;
                for (s = 0; s < stmt->cases[i].body_count; ++s) {
                    emit_stmt(out, &stmt->cases[i].body[s]);
                }
            }
            if (stmt->cases[i].stack_bytes > 0) {
                fprintf(out, "    addi sp, sp, %zu\n",
                        stmt->cases[i].stack_bytes);
            }
            fprintf(out, "    j %s\n", end);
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
    fprintf(out, "    addi sp, sp, -16\n");
    fprintf(out, "    sd s0, 0(sp)\n");
    fprintf(out, "    sd ra, 8(sp)\n");
    fprintf(out, "    mv s0, sp\n");
    if (function->stack_bytes > 0) {
        fprintf(out, "    addi sp, sp, -%zu\n", function->stack_bytes);
    }
    /* Materialize parameters: a0-a7 first, then stack arguments above the
     * saved frame record. */
    for (i = 0; i < function->param_count; ++i) {
        if (i < 8) {
            fprintf(out, "    sd a%zu, -%zu(s0)\n", i, slot_offset(i));
        } else {
            fprintf(out, "    ld t0, %zu(s0)\n", 16 + (i - 8) * 8);
            fprintf(out, "    sd t0, -%zu(s0)\n", slot_offset(i));
        }
    }
    for (i = 0; i < function->body_count; ++i) {
        emit_stmt(out, &function->body[i]);
    }
    fprintf(out, "    li a0, 0\n");
    emit_epilogue(out);
}

static void emit_strings(FILE *out, const Program *program)
{
    size_t i;

    fprintf(out, ".section .rodata\n");
    for (i = 0; i < program->string_count; ++i) {
        const StringLiteral *string = &program->strings[i];
        size_t j;

        fprintf(out, "str_%zu: .byte ", i);
        for (j = 0; j < string->length; ++j) {
            if (j > 0) {
                fprintf(out, ", ");
            }
            fprintf(out, "0x%02X", (unsigned char)string->bytes[j]);
        }
        fprintf(out, "%s0x00\n", string->length > 0 ? ", " : "");
    }
    fprintf(out, ".text\n");
}

static void emit_overflow_alias(FILE *out)
{
    fprintf(out, "__ess_arena_overflow:\n");
    fprintf(out, "    j ess_arena_overflow\n");
}

int codegen_riscv64(FILE *out, const Program *program, char *err, size_t err_size)
{
    size_t i;

    for (i = 0; i < program->function_count; ++i) {
        size_t s;
        for (s = 0; s < program->functions[i].body_count; ++s) {
            if (!check_stmt(&program->functions[i].body[s], err, err_size)) {
                return 0;
            }
        }
    }

    label_counter = 0;
    fprintf(out, "/* Generated by essc -- E// RISC-V 64 backend */\n");
    fprintf(out, ".option norelax\n");
    fprintf(out, ".global main\n");
    for (i = 0; i < program->function_count; ++i) {
        if (program->functions[i].is_extern) {
            fprintf(out, ".extern %s\n", program->functions[i].name);
        }
    }

    emit_strings(out, program);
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
    fprintf(out, "\n");
    emit_overflow_alias(out);
    return 1;
}
