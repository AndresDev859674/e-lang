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
        expr->kind == EXPR_FIELD || expr->elem_size > 8) {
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
        stmt->kind == STMT_VEC_PUSH || stmt->elem_size > 8) {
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
    case EXPR_MOVE:
        emit_load(out, expr, reg);
        break;

    case EXPR_INDEX:
        if (expr->reg_name != NULL) {
            fprintf(out, "    addi sp, sp, -8\n");
            fprintf(out, "    sd %s, 0(sp)\n", expr->reg_name);
        }
        emit_expr(out, expr->sub, "t0");       /* byte index */
        if (expr->reg_name != NULL) {
            fprintf(out, "    ld t1, 0(sp)\n");
            fprintf(out, "    addi sp, sp, 8\n");
        } else {
            fprintf(out, "    ld t1, -%zu(s0)\n", slot_offset(expr->slot));
        }
        fprintf(out, "    add t1, t1, t0\n");
        if (expr->elem_size == 2) {
            fprintf(out, "    lh a0, 0(t1)\n");
            if (endian_needs_swap(expr->endian, 16)) {
                emit_byte_swap(out, "a0", 2);
            }
        } else if (expr->elem_size == 4) {
            fprintf(out, "    lw a0, 0(t1)\n");
            if (endian_needs_swap(expr->endian, 32)) {
                emit_byte_swap(out, "a0", 4);
            }
        } else if (expr->elem_size == 8) {
            fprintf(out, "    ld a0, 0(t1)\n");
            if (endian_needs_swap(expr->endian, 64)) {
                emit_byte_swap(out, "a0", 8);
            }
        } else {
            fprintf(out, "    lbu a0, 0(t1)\n");
        }
        if (strcmp(reg, "a0") != 0) {
            fprintf(out, "    mv %s, a0\n", reg);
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
        fprintf(out, "    ld a0, -%zu(s0)\n", slot_offset(expr->slot));
        fprintf(out, "    ld a0, 0(a0)\n");
        if (strcmp(reg, "a0") != 0) {
            fprintf(out, "    mv %s, a0\n", reg);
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
    case STMT_ASSIGN:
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
        if (stmt->reg_name != NULL) {
            fprintf(out, "    addi sp, sp, -8\n");
            fprintf(out, "    sd %s, 0(sp)\n", stmt->reg_name);
        }
        emit_expr(out, &stmt->index, "t0");
        fprintf(out, "    addi sp, sp, -8\n");
        fprintf(out, "    sd t0, 0(sp)\n");
        emit_expr(out, &stmt->value, "a0");
        if (endian_needs_swap(stmt->endian, stmt->elem_size * 8)) {
            emit_byte_swap(out, "a0", stmt->elem_size);
        }
        fprintf(out, "    ld t0, 0(sp)\n");
        fprintf(out, "    addi sp, sp, 8\n");
        if (stmt->reg_name != NULL) {
            fprintf(out, "    ld t1, 0(sp)\n");
            fprintf(out, "    addi sp, sp, 8\n");
        } else {
            fprintf(out, "    ld t1, -%zu(s0)\n", slot_offset(stmt->slot));
        }
        fprintf(out, "    add t1, t1, t0\n");
        if (stmt->elem_size == 2) {
            fprintf(out, "    sh a0, 0(t1)\n");
        } else if (stmt->elem_size == 4) {
            fprintf(out, "    sw a0, 0(t1)\n");
        } else if (stmt->elem_size == 8) {
            fprintf(out, "    sd a0, 0(t1)\n");
        } else {
            fprintf(out, "    sb a0, 0(t1)\n");
        }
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
        for (i = 0; i < stmt->arg_count && i < 3; ++i) {
            emit_expr(out, &stmt->args[i], regs[i]);
        }
        fprintf(out, "    call %s\n", helper);
        break;
    }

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

    emit_strings(out, program);
    platform_emit_program_entry(out, "main");
    fprintf(out, "\n");

    for (i = 0; i < program->function_count; ++i) {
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
