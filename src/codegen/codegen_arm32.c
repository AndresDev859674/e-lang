#include "codegen_arm32.h"

#include "common.h"
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ARM AAPCS value model: r0 is the accumulator and return value, r1/r2/r3
 * are scratch, r11 is the frame pointer, and slots are 8-byte aligned words
 * below r11. The target is little-endian, so byte order swaps use rev. */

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
static void emit_expr(FILE *out, const Expr *expr, const char *reg);
static void emit_branch_false(FILE *out, const Expr *cond, const char *label);

static void emit_byte_swap(FILE *out, const char *reg, int bytes);

static int expr_is_aggregate(const Expr *expr)
{
    return expr->array_count > 0 || expr->type == TYPE_STRUCT;
}

/* Aggregate address into r2, then copied to dest. Slots are 8 bytes. */
static void emit_aggregate_addr(FILE *out, const Expr *expr, const char *dest)
{
    if (expr->kind == EXPR_IDENT) {
        if (expr->reg_name != NULL) {
            fprintf(out, "    mov r2, %s\n", expr->reg_name);
        } else {
            fprintf(out, "    sub r2, r11, #%zu\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
        }
    } else if (expr->kind == EXPR_INDEX) {
        if (expr->reg_name != NULL) {
            fprintf(out, "    mov r2, %s\n", expr->reg_name);
        } else if (expr->base_is_array) {
            fprintf(out, "    sub r2, r11, #%zu\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
        } else {
            fprintf(out, "    ldr r2, [r11, #-%zu]\n", slot_offset(expr->slot));
        }
        fprintf(out, "    push {r2}\n");
        emit_expr(out, expr->sub, "r1");
        if (expr->stride > 1) {
            fprintf(out, "    ldr r3, =%zu\n", expr->stride);
            fprintf(out, "    mul r1, r1, r3\n");
        }
        fprintf(out, "    pop {r2}\n");
        fprintf(out, "    add r2, r2, r1\n");
    } else if (expr->kind == EXPR_FIELD) {
        if (expr->sub != NULL) {
            if (expr->reg_name != NULL) {
                fprintf(out, "    mov r2, %s\n", expr->reg_name);
            } else if (expr->base_is_array) {
                fprintf(out, "    sub r2, r11, #%zu\n",
                        slot_offset(expr->slot + expr->block_slots - 1));
            } else {
                fprintf(out, "    ldr r2, [r11, #-%zu]\n", slot_offset(expr->slot));
            }
            fprintf(out, "    push {r2}\n");
            emit_expr(out, expr->sub, "r1");
            if (expr->stride > 1) {
                fprintf(out, "    ldr r3, =%zu\n", expr->stride);
                fprintf(out, "    mul r1, r1, r3\n");
            }
            fprintf(out, "    pop {r2}\n");
            fprintf(out, "    add r2, r2, r1\n");
        } else if (expr->base_is_ptr) {
            if (expr->reg_name != NULL) {
                fprintf(out, "    mov r2, %s\n", expr->reg_name);
            } else {
                fprintf(out, "    ldr r2, [r11, #-%zu]\n", slot_offset(expr->slot));
            }
        } else {
            fprintf(out, "    sub r2, r11, #%zu\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
        }
        if (expr->field_offset > 0) {
            fprintf(out, "    add r2, r2, #%zu\n", expr->field_offset);
        }
    }
    if (strcmp(dest, "r2") != 0) {
        fprintf(out, "    mov %s, r2\n", dest);
    }
}

static void emit_load_addr(FILE *out, const char *reg, int bytes,
                           int endian, int width)
{
    const char *dst = strcmp(reg, "r2") == 0 ? "r0" : reg;

    if (bytes == 1) {
        fprintf(out, "    ldrb %s, [r2]\n", dst);
    } else if (bytes == 2) {
        fprintf(out, "    ldrh %s, [r2]\n", dst);
    } else {
        fprintf(out, "    ldr %s, [r2]\n", dst);
    }
    if (endian_needs_swap(endian, width)) {
        emit_byte_swap(out, dst, bytes == 2 ? 2 : 4);
    }
    if (strcmp(dst, reg) != 0) {
        fprintf(out, "    mov %s, %s\n", reg, dst);
    }
}

static void emit_store_r0(FILE *out, int bytes, int endian, int width)
{
    if (endian_needs_swap(endian, width)) {
        emit_byte_swap(out, "r0", bytes == 2 ? 2 : 4);
    }
    if (bytes == 1) {
        fprintf(out, "    strb r0, [r2]\n");
    } else if (bytes == 2) {
        fprintf(out, "    strh r0, [r2]\n");
    } else {
        fprintf(out, "    str r0, [r2]\n");
    }
}

/* E//-to-E// call sequence for user-defined functions. Arguments are
 * evaluated left to right into an 8-byte-aligned outgoing area; the first
 * four go in r0-r3 (AAPCS) and the rest stay on the stack, result in r0. */
static void emit_user_call(FILE *out, const char *name, Expr *const *args,
                           size_t arg_count)
{
    size_t frame = ((arg_count * 4 + 7) / 8) * 8;
    size_t i;

    if (frame > 0) {
        fprintf(out, "    sub sp, sp, #%zu\n", frame);
    }
    for (i = 0; i < arg_count; ++i) {
        emit_expr(out, args[i], "r0");
        fprintf(out, "    str r0, [sp, #%zu]\n", i * 4);
    }
    for (i = 0; i < arg_count && i < 4; ++i) {
        fprintf(out, "    ldr r%zu, [sp, #%zu]\n", i, i * 4);
    }
    for (i = 4; i < arg_count; ++i) {
        fprintf(out, "    ldr r1, [sp, #%zu]\n", i * 4);
        fprintf(out, "    str r1, [sp, #%zu]\n", (i - 4) * 4);
    }
    fprintf(out, "    bl %s\n", name);
    if (frame > 0) {
        fprintf(out, "    add sp, sp, #%zu\n", frame);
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
        (expr->kind == EXPR_FIELD && expr->field_is_meta)) {
        snprintf(err, err_size, "str, vec<T> and .ptr/.len are not supported by arm32");
        return 0;
    }
    if ((expr->elem_size > 4 && expr->struct_def == NULL &&
         (expr->kind == EXPR_INDEX || expr->kind == EXPR_ALLOC ||
          expr->kind == EXPR_BINARY || expr->kind == EXPR_BITPACK ||
          (expr->kind == EXPR_FIELD && !expr->field_is_meta))) ||
        (endian_needs_swap(expr->endian, expr->width) && expr->width > 32)) {
        snprintf(err, err_size, "64-bit memory access or swap is not supported by arm32");
        return 0;
    }
    if (expr->layout != NULL) {
        for (i = 0; i < expr->layout->field_count; ++i) {
            if (expr->layout->fields[i].width > 32) {
                snprintf(err, err_size, "bitstruct field wider than 32 bits is not supported by arm32");
                return 0;
            }
        }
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
         stmt->elem_size > 4 && stmt->struct_def == NULL) ||
        (endian_needs_swap(stmt->endian, stmt->width) && stmt->width > 32)) {
        snprintf(err, err_size, "high-level or 64-bit memory construct is not supported by arm32");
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
    const char *instruction = bytes == 2 ? "rev16" : "rev";

    if (strcmp(reg, "r0") != 0) {
        fprintf(out, "    mov r0, %s\n", reg);
        fprintf(out, "    %s r0, r0\n", instruction);
        if (bytes == 2) {
            fprintf(out, "    lsr r0, r0, #16\n");
        }
        fprintf(out, "    mov %s, r0\n", reg);
    } else {
        fprintf(out, "    %s r0, r0\n", instruction);
        if (bytes == 2) {
            fprintf(out, "    lsr r0, r0, #16\n");
        }
    }
}

static void emit_load(FILE *out, const Expr *expr, const char *reg)
{
    if (expr->reg_name != NULL) {
        if (strcmp(reg, expr->reg_name) != 0) {
            fprintf(out, "    mov %s, %s\n", reg, expr->reg_name);
        }
    } else {
        fprintf(out, "    ldr %s, [r11, #-%zu]\n", reg, slot_offset(expr->slot));
    }
    if (expr->type != TYPE_PTR &&
        endian_needs_swap(expr->endian, expr->width)) {
        emit_byte_swap(out, reg, expr->width <= 16 ? 2 : 4);
    }
}

/* Restoring unsigned division helper: r0=dividend, r1=divisor;
 * returns quotient in r0 and remainder in r1. ARMv7 has no mandatory
 * hardware divide, so the loop keeps the backend self-contained. */
static void emit_div_helper(FILE *out)
{
    fprintf(out, "__ess_divmod:\n");
    fprintf(out, "    push {r4, lr}\n");
    fprintf(out, "    cmp r1, #0\n");
    fprintf(out, "    beq .Ldiv_done\n");
    fprintf(out, "    mov r4, #0\n");
    fprintf(out, ".Ldiv_loop:\n");
    fprintf(out, "    cmp r0, r1\n");
    fprintf(out, "    blo .Ldiv_done\n");
    fprintf(out, "    sub r0, r0, r1\n");
    fprintf(out, "    add r4, r4, #1\n");
    fprintf(out, "    b .Ldiv_loop\n");
    fprintf(out, ".Ldiv_done:\n");
    fprintf(out, "    mov r1, r0\n");
    fprintf(out, "    mov r0, r4\n");
    fprintf(out, "    pop {r4, pc}\n");
}

static void emit_expr(FILE *out, const Expr *expr, const char *reg)
{
    switch (expr->kind) {
    case EXPR_INT:
        fprintf(out, "    ldr r0, =%u\n", (unsigned int)expr->int_value);
        if (strcmp(reg, "r0") != 0) {
            fprintf(out, "    mov %s, r0\n", reg);
        }
        break;

    case EXPR_STRING:
        fprintf(out, "    ldr r0, =str_%zu\n", expr->string_index);
        if (strcmp(reg, "r0") != 0) {
            fprintf(out, "    mov %s, r0\n", reg);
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
        emit_aggregate_addr(out, expr, "r2");
        if (expr->type == TYPE_STRUCT) {
            if (strcmp(reg, "r2") != 0) {
                fprintf(out, "    mov %s, r2\n", reg);
            }
        } else {
            emit_load_addr(out, reg, expr->elem_size, expr->endian,
                           expr->elem_size * 8);
        }
        break;

    case EXPR_ALLOC:
        emit_expr(out, expr->sub, "r1");       /* requested size */
        fprintf(out, "    cmp r1, #0\n");
        fprintf(out, "    bmi __ess_arena_overflow\n");
        fprintf(out, "    ldr r3, [r11, #-%zu]\n", slot_offset(expr->used_slot));
        fprintf(out, "    ldr r2, [r11, #-%zu]\n", slot_offset(expr->base_slot));
        fprintf(out, "    ldr r4, =%lld\n", expr->capacity);
        fprintf(out, "    sub r4, r4, r3\n");
        fprintf(out, "    bmi __ess_arena_overflow\n");
        fprintf(out, "    cmp r1, r4\n");
        fprintf(out, "    bhi __ess_arena_overflow\n");
        fprintf(out, "    add r0, r2, r3\n");
        fprintf(out, "    add r3, r3, r1\n");
        fprintf(out, "    str r3, [r11, #-%zu]\n", slot_offset(expr->used_slot));
        if (strcmp(reg, "r0") != 0) {
            fprintf(out, "    mov %s, r0\n", reg);
        }
        break;

    case EXPR_BINARY: {
        unsigned long id = ++label_counter;
        char skip[32];
        const char *cond = NULL;
        size_t i;

        snprintf(skip, sizeof(skip), ".Lsetcc_%lu", id);
        emit_expr(out, expr->sub, "r0");
        fprintf(out, "    push {r0}\n");
        emit_expr(out, expr->right, "r0");
        fprintf(out, "    mov r1, r0\n");
        fprintf(out, "    pop {r0}\n");
        switch (expr->op) {
        case BINOP_ADD: fprintf(out, "    add r0, r0, r1\n"); break;
        case BINOP_SUB: fprintf(out, "    sub r0, r0, r1\n"); break;
        case BINOP_MUL: fprintf(out, "    mul r0, r0, r1\n"); break;
        case BINOP_DIV:
        case BINOP_MOD:
            fprintf(out, "    bl __ess_divmod\n");
            if (expr->op == BINOP_MOD) {
                fprintf(out, "    mov r0, r1\n");
            }
            break;
        case BINOP_SHL: fprintf(out, "    lsl r0, r0, r1\n"); break;
        case BINOP_SHR: fprintf(out, "    lsr r0, r0, r1\n"); break;
        case BINOP_AND: fprintf(out, "    and r0, r0, r1\n"); break;
        case BINOP_OR: fprintf(out, "    orr r0, r0, r1\n"); break;
        case BINOP_XOR: fprintf(out, "    eor r0, r0, r1\n"); break;
        default:
            switch (expr->op) {
            case BINOP_EQ: cond = "eq"; break;
            case BINOP_NE: cond = "ne"; break;
            case BINOP_LT: cond = "lt"; break;
            case BINOP_LE: cond = "le"; break;
            case BINOP_GT: cond = "gt"; break;
            case BINOP_GE: cond = "ge"; break;
            default: cond = "eq"; break;
            }
            fprintf(out, "    cmp r0, r1\n");
            fprintf(out, "    mov r0, #0\n");
            fprintf(out, "    mov%s r0, #1\n", cond);
            (void)i;
            (void)skip;
            break;
        }
        if (strcmp(reg, "r0") != 0) {
            fprintf(out, "    mov %s, r0\n", reg);
        }
        break;
    }

    case EXPR_UNARY:
        emit_expr(out, expr->sub, "r0");
        if (expr->op == UNOP_NEG) {
            fprintf(out, "    rsb r0, r0, #0\n");
        } else if (expr->op == UNOP_NOT) {
            fprintf(out, "    cmp r0, #0\n");
            fprintf(out, "    moveq r0, #1\n");
            fprintf(out, "    movne r0, #0\n");
        } else {
            fprintf(out, "    mvn r0, r0\n");
        }
        if (strcmp(reg, "r0") != 0) {
            fprintf(out, "    mov %s, r0\n", reg);
        }
        break;

    case EXPR_CALL:
        emit_user_call(out, expr->name, expr->args, expr->arg_count);
        if (strcmp(reg, "r0") != 0) {
            fprintf(out, "    mov %s, r0\n", reg);
        }
        break;

    case EXPR_STRUCT_LIT:
    case EXPR_ARRAY_LIT:
        /* Aggregate literals are flattened into STMT_LET initializers. */
        break;

    case EXPR_SIZEOF:
        fprintf(out, "    ldr r0, =%u\n", (unsigned int)expr->type_size);
        if (strcmp(reg, "r0") != 0) {
            fprintf(out, "    mov %s, r0\n", reg);
        }
        break;

    case EXPR_BITPACK: {
        const BitStruct *layout = expr->layout;
        size_t value_index = 0;
        size_t cursor = 0;
        size_t i;
        int big = expr->endian == ENDIAN_BIG;

        fprintf(out, "    mov r0, #0\n");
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
            fprintf(out, "    push {r0}\n");
            emit_expr(out, expr->items[value_index], "r1");
            fprintf(out, "    ldr r2, =%u\n",
                    field->width >= 32 ? 0xFFFFFFFFu
                                       : (unsigned int)((1u << field->width) - 1u));
            fprintf(out, "    and r1, r1, r2\n");
            if (shift > 0) {
                fprintf(out, "    lsl r1, r1, #%zu\n", shift);
            }
            fprintf(out, "    pop {r0}\n");
            fprintf(out, "    orr r0, r0, r1\n");
            cursor += (size_t)field->width;
            ++value_index;
        }
        if (strcmp(reg, "r0") != 0) {
            fprintf(out, "    mov %s, r0\n", reg);
        }
        break;
    }

    case EXPR_FIELD:
        if (expr->field_is_meta) {
            fprintf(out, "    ldr r0, [r11, #-%zu]\n", slot_offset(expr->slot));
            fprintf(out, "    ldr r0, [r0]\n");
            if (strcmp(reg, "r0") != 0) {
                fprintf(out, "    mov %s, r0\n", reg);
            }
            break;
        }
        emit_aggregate_addr(out, expr, "r2");
        if (expr->type == TYPE_STRUCT || expr->array_count > 0) {
            if (strcmp(reg, "r2") != 0) {
                fprintf(out, "    mov %s, r2\n", reg);
            }
        } else {
            emit_load_addr(out, reg, (int)expr->elem_size, expr->endian,
                           expr->width);
        }
        break;

    case EXPR_BUILTIN: {
        static const char *const regs[] = { "r0", "r1", "r2", "r3" };
        const char *helper = NULL;
        size_t i;

        if (strcmp(expr->name, "argc") == 0 ||
            strcmp(expr->name, "argv") == 0 ||
            strcmp(expr->name, "rdtsc") == 0) {
            fprintf(out, "    mov r0, #0\n");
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
            fprintf(out, "    bl %s\n", helper);
        } else {
            fprintf(out, "    mov r0, #-1\n");
        }
        if (strcmp(reg, "r0") != 0) {
            fprintf(out, "    mov %s, r0\n", reg);
        }
        break;
    }
    }
}

static void emit_epilogue(FILE *out)
{
    fprintf(out, "    mov sp, r11\n");
    fprintf(out, "    pop {r11, pc}\n");
}

static void emit_branch_false(FILE *out, const Expr *cond, const char *label)
{
    if (cond->kind == EXPR_BINARY &&
        (cond->op == BINOP_EQ || cond->op == BINOP_NE ||
         cond->op == BINOP_LT || cond->op == BINOP_LE ||
         cond->op == BINOP_GT || cond->op == BINOP_GE)) {
        const char *cond_jump = NULL;
        switch (cond->op) {
        case BINOP_EQ: cond_jump = "ne"; break;
        case BINOP_NE: cond_jump = "eq"; break;
        case BINOP_LT: cond_jump = "ge"; break;
        case BINOP_LE: cond_jump = "gt"; break;
        case BINOP_GT: cond_jump = "le"; break;
        case BINOP_GE: cond_jump = "lt"; break;
        default: break;
        }
        emit_expr(out, cond->sub, "r0");
        fprintf(out, "    push {r0}\n");
        emit_expr(out, cond->right, "r0");
        fprintf(out, "    mov r1, r0\n");
        fprintf(out, "    pop {r0}\n");
        fprintf(out, "    cmp r0, r1\n");
        fprintf(out, "    b%s %s\n", cond_jump != NULL ? cond_jump : "eq", label);
    } else {
        emit_expr(out, cond, "r0");
        fprintf(out, "    cmp r0, #0\n");
        fprintf(out, "    beq %s\n", label);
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
                fprintf(out, "    mov r0, #0\n");
                fprintf(out, "    str r0, [r11, #-%zu]\n",
                        slot_offset(stmt->slot + stmt->block_slots - k - 1));
            }
            for (k = 0; k < stmt->init_count; ++k) {
                fprintf(out, "    sub r2, r11, #%zu\n",
                        slot_offset(stmt->slot + stmt->block_slots - 1));
                if (stmt->inits[k].offset > 0) {
                    fprintf(out, "    add r2, r2, #%zu\n", stmt->inits[k].offset);
                }
                fprintf(out, "    push {r2}\n");
                emit_expr(out, stmt->inits[k].value, "r0");
                fprintf(out, "    pop {r2}\n");
                emit_store_r0(out, stmt->inits[k].elem_size,
                              stmt->inits[k].endian, stmt->inits[k].width);
            }
            break;
        }
        /* fall through */
    case STMT_ASSIGN:
        if (stmt->kind == STMT_ASSIGN && stmt->field != NULL) {
            if (stmt->base_is_ptr) {
                if (stmt->reg_name != NULL) {
                    fprintf(out, "    mov r2, %s\n", stmt->reg_name);
                } else {
                    fprintf(out, "    ldr r2, [r11, #-%zu]\n",
                            slot_offset(stmt->slot));
                }
            } else {
                fprintf(out, "    sub r2, r11, #%zu\n",
                        slot_offset(stmt->slot + stmt->block_slots - 1));
            }
            if (stmt->field_offset > 0) {
                fprintf(out, "    add r2, r2, #%zu\n", stmt->field_offset);
            }
            fprintf(out, "    push {r2}\n");
            emit_expr(out, &stmt->value, "r0");
            fprintf(out, "    pop {r2}\n");
            emit_store_r0(out, stmt->elem_size, stmt->endian, stmt->width);
            break;
        }
        emit_expr(out, &stmt->value, "r0");
        if (stmt->type != TYPE_PTR &&
            endian_needs_swap(stmt->endian, stmt->width)) {
            emit_byte_swap(out, "r0", stmt->width <= 16 ? 2 : 4);
        }
        if (stmt->reg_name != NULL) {
            if (strcmp(stmt->reg_name, "r0") != 0) {
                fprintf(out, "    mov %s, r0\n", stmt->reg_name);
            }
        } else {
            fprintf(out, "    str r0, [r11, #-%zu]\n", slot_offset(stmt->slot));
        }
        break;

    case STMT_REG:
        emit_expr(out, &stmt->value, "r0");
        if (strcmp(stmt->reg_name, "r0") != 0) {
            fprintf(out, "    mov %s, r0\n", stmt->reg_name);
        }
        break;

    case STMT_VEC_PUSH:
        /* Rejected by validation: the ARM backend has no session runtime. */
        break;

    case STMT_INDEX_SET:
        if (stmt->base_is_array) {
            fprintf(out, "    sub r2, r11, #%zu\n",
                    slot_offset(stmt->slot + stmt->block_slots - 1));
        } else if (stmt->reg_name != NULL) {
            fprintf(out, "    mov r2, %s\n", stmt->reg_name);
        } else {
            fprintf(out, "    ldr r2, [r11, #-%zu]\n", slot_offset(stmt->slot));
        }
        fprintf(out, "    push {r2}\n");
        emit_expr(out, &stmt->index, "r1");
        if (stmt->stride > 1) {
            fprintf(out, "    ldr r3, =%zu\n", stmt->stride);
            fprintf(out, "    mul r1, r1, r3\n");
        }
        fprintf(out, "    pop {r2}\n");
        fprintf(out, "    add r2, r2, r1\n");
        if (stmt->field != NULL && stmt->field_offset > 0) {
            fprintf(out, "    add r2, r2, #%zu\n", stmt->field_offset);
        }
        fprintf(out, "    push {r2}\n");
        emit_expr(out, &stmt->value, "r0");
        fprintf(out, "    pop {r2}\n");
        emit_store_r0(out, stmt->elem_size, stmt->endian, stmt->width);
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
            static const char *const regs[] = { "r0", "r1", "r2" };
            emit_expr(out, &stmt->args[i], regs[i]);
        }
        fprintf(out, "    bl %s\n", helper);
        break;
    }

    case STMT_ASSERT:
        /* The analyzer lowers assert into if + sys_write + sys_exit. */
        break;

    case STMT_RET:
        emit_expr(out, &stmt->value, "r0");
        emit_epilogue(out);
        break;

    case STMT_BLOCK:
    case STMT_HIGH:
    case STMT_LOW:
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    sub sp, sp, #%zu\n", stmt->stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    add sp, sp, #%zu\n", stmt->stack_bytes);
        }
        break;

    case STMT_SESSION:
    case STMT_ARENA:
        fprintf(out, "    sub sp, sp, #%zu\n", stmt->stack_bytes);
        fprintf(out, "    ldr r0, =%lld\n", stmt->capacity);
        fprintf(out, "    bl ess_arena_create\n");
        fprintf(out, "    str r0, [r11, #-%zu]\n", slot_offset(stmt->base_slot));
        fprintf(out, "    mov r1, #0\n");
        fprintf(out, "    str r1, [r11, #-%zu]\n", slot_offset(stmt->used_slot));
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        fprintf(out, "    ldr r0, [r11, #-%zu]\n", slot_offset(stmt->base_slot));
        fprintf(out, "    bl ess_arena_destroy\n");
        fprintf(out, "    mov r1, #0\n");
        fprintf(out, "    str r1, [r11, #-%zu]\n", slot_offset(stmt->base_slot));
        fprintf(out, "    str r1, [r11, #-%zu]\n", slot_offset(stmt->used_slot));
        fprintf(out, "    add sp, sp, #%zu\n", stmt->stack_bytes);
        break;

    case STMT_IF: {
        unsigned long id = ++label_counter;
        char otherwise[32];
        char end[32];
        snprintf(otherwise, sizeof(otherwise), ".Lif_else_%lu", id);
        snprintf(end, sizeof(end), ".Lif_end_%lu", id);
        emit_branch_false(out, &stmt->cond, stmt->else_count > 0 ? otherwise : end);
        if (stmt->then_stack_bytes > 0) {
            fprintf(out, "    sub sp, sp, #%zu\n", stmt->then_stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->then_stack_bytes > 0) {
            fprintf(out, "    add sp, sp, #%zu\n", stmt->then_stack_bytes);
        }
        if (stmt->else_count > 0) {
            fprintf(out, "    b %s\n", end);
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
        fprintf(out, "    b %s\n", start);
        fprintf(out, "%s:\n", end);
        break;
    }

    case STMT_SWITCH: {
        unsigned long id = ++label_counter;
        char end[32];
        int default_index = -1;
        snprintf(end, sizeof(end), ".Lswitch_end_%lu", id);
        emit_expr(out, &stmt->cond, "r0");
        for (i = 0; i < stmt->case_count; ++i) {
            if (stmt->cases[i].is_default) {
                default_index = (int)i;
                continue;
            }
            fprintf(out, "    ldr r1, =%lld\n", stmt->cases[i].value);
            fprintf(out, "    cmp r0, r1\n");
            fprintf(out, "    beq .Lswitch_case_%lu_%zu\n", id, i);
        }
        if (default_index >= 0) {
            fprintf(out, "    b .Lswitch_default_%lu\n", id);
        } else {
            fprintf(out, "    b %s\n", end);
        }
        for (i = 0; i < stmt->case_count; ++i) {
            if (stmt->cases[i].is_default) {
                fprintf(out, ".Lswitch_default_%lu:\n", id);
            } else {
                fprintf(out, ".Lswitch_case_%lu_%zu:\n", id, i);
            }
            if (stmt->cases[i].stack_bytes > 0) {
                fprintf(out, "    sub sp, sp, #%zu\n",
                        stmt->cases[i].stack_bytes);
            }
            {
                size_t s;
                for (s = 0; s < stmt->cases[i].body_count; ++s) {
                    emit_stmt(out, &stmt->cases[i].body[s]);
                }
            }
            if (stmt->cases[i].stack_bytes > 0) {
                fprintf(out, "    add sp, sp, #%zu\n",
                        stmt->cases[i].stack_bytes);
            }
            fprintf(out, "    b %s\n", end);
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
    fprintf(out, "    push {r11, lr}\n");
    fprintf(out, "    mov r11, sp\n");
    if (function->stack_bytes > 0) {
        fprintf(out, "    sub sp, sp, #%zu\n", function->stack_bytes);
    }
    /* Materialize parameters: r0-r3 first, then stack arguments above the
     * saved frame pointer pair. */
    for (i = 0; i < function->param_count; ++i) {
        if (i < 4) {
            fprintf(out, "    str r%zu, [r11, #-%zu]\n", i, slot_offset(i));
        } else {
            fprintf(out, "    ldr r0, [r11, #%zu]\n", 8 + i * 4);
            fprintf(out, "    str r0, [r11, #-%zu]\n", slot_offset(i));
        }
    }
    for (i = 0; i < function->body_count; ++i) {
        emit_stmt(out, &function->body[i]);
    }
    fprintf(out, "    mov r0, #0\n");
    emit_epilogue(out);
    fprintf(out, "    .ltorg\n");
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

/* The overflow label is instruction selection, not an OS service: both
 * backends route allocation failure to ess_exit through it. */
static void emit_overflow_alias(FILE *out)
{
    fprintf(out, "__ess_arena_overflow:\n");
    fprintf(out, "    b ess_arena_overflow\n");
}

int codegen_arm32(FILE *out, const Program *program, char *err, size_t err_size)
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
    fprintf(out, "/* Generated by essc -- E// ARMv7 backend */\n");
    fprintf(out, ".syntax unified\n");
    fprintf(out, ".arm\n");
    fprintf(out, ".global main\n");
    for (i = 0; i < program->function_count; ++i) {
        if (program->functions[i].is_extern) {
            fprintf(out, ".extern %s\n", program->functions[i].name);
        }
    }

    emit_strings(out, program);
    platform_emit_program_entry(out, "main");
    fprintf(out, "\n");
    emit_div_helper(out);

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
    fprintf(out, "    .ltorg\n");
    return 1;
}
