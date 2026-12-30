#include "codegen_mips.h"

#include "common.h"
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* MIPS32/MIPS64 value model: $v0 is the accumulator and return value,
 * $a0-$a3 carry call arguments, $t0-$t3 are scratch, $fp is the frame
 * pointer, $sp stays 16-byte aligned. Branch and jump delay slots are
 * explicitly filled with nop. */

static unsigned long label_counter;
static int is_64;
static int target_little_endian;
static int slot_bytes;

static const char *ld_op;   /* word/dword load */
static const char *sd_op;   /* word/dword store */
static const char *add_op;  /* word/dword add */
static const char *sub_op;
static const char *addi_op;
static const char *li_op;
static const char *la_op;
static const char *sll_op;
static const char *srl_op;
static const char *sllv_op;
static const char *srlv_op;
static const char *mult_op;
static const char *div_op;

static int endian_needs_swap(int endian, int width)
{
    if (width <= 8) {
        return 0;
    }
    if (target_little_endian) {
        return endian == ENDIAN_BIG;
    }
    return endian == ENDIAN_LITTLE;
}

static size_t slot_offset(size_t slot)
{
    return (size_t)slot_bytes * (slot + 1);
}

static void emit_sp_adjust(FILE *out, long long delta)
{
    if (delta == 0) {
        return;
    }
    if (delta >= -32768 && delta <= 32767) {
        fprintf(out, "    %s $sp, $sp, %lld\n", addi_op, delta);
    } else {
        fprintf(out, "    %s $t3, %lld\n", li_op, delta);
        fprintf(out, "    %s $sp, $sp, $t3\n", add_op);
    }
}

static void emit_push(FILE *out, const char *reg)
{
    emit_sp_adjust(out, -slot_bytes);
    fprintf(out, "    %s %s, 0($sp)\n", sd_op, reg);
}

static void emit_pop(FILE *out, const char *reg)
{
    fprintf(out, "    %s %s, 0($sp)\n", ld_op, reg);
    emit_sp_adjust(out, slot_bytes);
}

static void emit_expr(FILE *out, const Expr *expr);   /* result in $v0 */

/* E//-to-E// call sequence for user-defined functions. Arguments are
 * evaluated left to right into a 16-byte-aligned outgoing area; $a0-$a3
 * carry the first four (MIPS o32/n64 style) and the rest stay on the stack. */
static void emit_user_call(FILE *out, const char *name, Expr *const *args,
                           size_t arg_count)
{
    size_t frame = ((arg_count * (size_t)slot_bytes + 15) / 16) * 16;
    size_t i;

    if (frame > 0) {
        emit_sp_adjust(out, -(long long)frame);
    }
    for (i = 0; i < arg_count; ++i) {
        emit_expr(out, args[i]);
        fprintf(out, "    %s $v0, %zu($sp)\n", sd_op, i * (size_t)slot_bytes);
    }
    for (i = 0; i < arg_count && i < 4; ++i) {
        fprintf(out, "    %s $a%zu, %zu($sp)\n", ld_op, i,
                i * (size_t)slot_bytes);
    }
    for (i = 4; i < arg_count; ++i) {
        fprintf(out, "    %s $t0, %zu($sp)\n", ld_op, i * (size_t)slot_bytes);
        fprintf(out, "    %s $t0, %zu($sp)\n", sd_op,
                (i - 4) * (size_t)slot_bytes);
    }
    fprintf(out, "    jal %s\n", name);
    fprintf(out, "    nop\n");
    if (frame > 0) {
        emit_sp_adjust(out, (long long)frame);
    }
}

/* Reverse the low `bytes` bytes of `reg`. Clobbers $t0-$t3. */
static void emit_byte_swap(FILE *out, const char *reg, int bytes)
{
    unsigned long id = ++label_counter;
    char start[32];
    char end[32];

    if (bytes <= 1) {
        return;
    }
    snprintf(start, sizeof(start), ".Lswap_%lu", id);
    snprintf(end, sizeof(end), ".Lswap_end_%lu", id);

    /* Keep `reg` intact while rebuilding it; shuffle through $v0. */
    if (strcmp(reg, "$v0") != 0) {
        fprintf(out, "    move $v0, %s\n", reg);
    }
    fprintf(out, "    move $t1, $v0\n");   /* source, shifting right */
    fprintf(out, "    %s $t3, 0\n", li_op);/* output accumulator */
    fprintf(out, "    %s $t2, 0\n", li_op);/* byte counter */
    /* rename accumulator registers: reuse $t3 out, $t1 in, $t2 count, $t0 byte */
    fprintf(out, "%s:\n", start);
    fprintf(out, "    andi $t0, $t1, 0xFF\n");
    fprintf(out, "    %s $t3, $t3, 8\n", sll_op);
    fprintf(out, "    or $t3, $t3, $t0\n");
    fprintf(out, "    %s $t1, $t1, 8\n", srl_op);
    fprintf(out, "    %s $t2, $t2, 1\n", addi_op);
    fprintf(out, "    sltiu $t0, $t2, %d\n", bytes);
    fprintf(out, "    bnez $t0, %s\n", start);
    fprintf(out, "    nop\n");
    fprintf(out, "    move $v0, $t3\n");
    if (strcmp(reg, "$v0") != 0) {
        fprintf(out, "    move %s, $v0\n", reg);
    }
    (void)end;
}

static int expr_is_aggregate(const Expr *expr)
{
    return expr->array_count > 0 || expr->type == TYPE_STRUCT;
}

/* Aggregate address into $t1, then copied to dest. */
static void emit_aggregate_addr(FILE *out, const Expr *expr, const char *dest)
{
    if (expr->kind == EXPR_IDENT) {
        if (expr->reg_name != NULL) {
            fprintf(out, "    move $t1, $%s\n", expr->reg_name);
        } else if (slot_offset(expr->slot + expr->block_slots - 1) <= 32767) {
            fprintf(out, "    %s $t1, $fp, -%zu\n", addi_op,
                    slot_offset(expr->slot + expr->block_slots - 1));
        } else {
            fprintf(out, "    %s $t1, %zu\n", li_op,
                    slot_offset(expr->slot + expr->block_slots - 1));
            fprintf(out, "    %s $t1, $fp, $t1\n", sub_op);
        }
    } else if (expr->kind == EXPR_INDEX) {
        if (expr->reg_name != NULL) {
            fprintf(out, "    move $t1, $%s\n", expr->reg_name);
        } else if (expr->base_is_array) {
            fprintf(out, "    %s $t1, $fp, -%zu\n", addi_op,
                    slot_offset(expr->slot + expr->block_slots - 1));
        } else {
            fprintf(out, "    %s $t1, -%zu($fp)\n", ld_op, slot_offset(expr->slot));
        }
        emit_push(out, "$t1");
        emit_expr(out, expr->sub);
        fprintf(out, "    move $t0, $v0\n");
        emit_pop(out, "$t1");
        if (expr->stride > 1) {
            fprintf(out, "    %s $t2, %zu\n", li_op, expr->stride);
            fprintf(out, "    mult $t0, $t2\n");
            fprintf(out, "    mflo $t0\n");
        }
        fprintf(out, "    %s $t1, $t1, $t0\n", add_op);
    } else if (expr->kind == EXPR_FIELD) {
        if (expr->sub != NULL) {
            if (expr->reg_name != NULL) {
                fprintf(out, "    move $t1, $%s\n", expr->reg_name);
            } else if (expr->base_is_array) {
                fprintf(out, "    %s $t1, $fp, -%zu\n", addi_op,
                        slot_offset(expr->slot + expr->block_slots - 1));
            } else {
                fprintf(out, "    %s $t1, -%zu($fp)\n", ld_op,
                        slot_offset(expr->slot));
            }
            emit_push(out, "$t1");
            emit_expr(out, expr->sub);
            fprintf(out, "    move $t0, $v0\n");
            emit_pop(out, "$t1");
            if (expr->stride > 1) {
                fprintf(out, "    %s $t2, %zu\n", li_op, expr->stride);
                fprintf(out, "    mult $t0, $t2\n");
                fprintf(out, "    mflo $t0\n");
            }
            fprintf(out, "    %s $t1, $t1, $t0\n", add_op);
        } else if (expr->base_is_ptr) {
            if (expr->reg_name != NULL) {
                fprintf(out, "    move $t1, $%s\n", expr->reg_name);
            } else {
                fprintf(out, "    %s $t1, -%zu($fp)\n", ld_op,
                        slot_offset(expr->slot));
            }
        } else {
            fprintf(out, "    %s $t1, $fp, -%zu\n", addi_op,
                    slot_offset(expr->slot + expr->block_slots - 1));
        }
        if (expr->field_offset > 0) {
            fprintf(out, "    %s $t1, $t1, %zu\n", addi_op, expr->field_offset);
        }
    }
    if (strcmp(dest, "$t1") != 0) {
        fprintf(out, "    move %s, $t1\n", dest);
    }
}

static void emit_load_addr(FILE *out, int bytes, int endian, int width)
{
    if (bytes == 1) {
        fprintf(out, "    lbu $v0, 0($t1)\n");
    } else if (bytes == 2) {
        fprintf(out, "    lhu $v0, 0($t1)\n");
    } else if (bytes == 4 || !is_64) {
        fprintf(out, "    lw $v0, 0($t1)\n");
    } else {
        fprintf(out, "    ld $v0, 0($t1)\n");
    }
    if (endian_needs_swap(endian, width)) {
        emit_byte_swap(out, "$v0", bytes);
    }
}

static void emit_store_v0(FILE *out, int bytes, int endian, int width)
{
    if (endian_needs_swap(endian, width)) {
        /* The swap helper uses $t0-$t3; preserve the store address. */
        emit_push(out, "$t1");
        emit_byte_swap(out, "$v0", bytes);
        emit_pop(out, "$t1");
    }
    if (bytes == 1) {
        fprintf(out, "    sb $v0, 0($t1)\n");
    } else if (bytes == 2) {
        fprintf(out, "    sh $v0, 0($t1)\n");
    } else if (bytes == 4 || !is_64) {
        fprintf(out, "    sw $v0, 0($t1)\n");
    } else {
        fprintf(out, "    sd $v0, 0($t1)\n");
    }
}

static void emit_load(FILE *out, const Expr *expr)   /* result in $v0 */
{    if (expr->reg_name != NULL) {
        fprintf(out, "    move $v0, $%s\n", expr->reg_name);
    } else {
        fprintf(out, "    %s $v0, -%zu($fp)\n", ld_op, slot_offset(expr->slot));
    }
    if (expr->type != TYPE_PTR &&
        endian_needs_swap(expr->endian, expr->width)) {
        int bytes = expr->width <= 8 ? 1
                  : (expr->width <= 16 ? 2
                  : (expr->width <= 32 ? 4 : 8));
        emit_byte_swap(out, "$v0", bytes);
    }
}

/* Arguments land in $a0..$a3 (first four); extra arguments are not used
 * by generated calls in this backend. */
static void emit_call_args(FILE *out, Expr *const *args, size_t arg_count,
                           const char *helper)
{
    static const char *const call_regs[4] = { "$a0", "$a1", "$a2", "$a3" };
    size_t n = arg_count < 4 ? arg_count : 4;
    size_t i;

    /* Evaluate in source order; pop in reverse order to restore registers. */
    if (arg_count > 4) {
        /* Keep within the required integer register arguments. */
        arg_count = 4;
    }
    n = arg_count;
    for (i = 0; i < n; ++i) {
        emit_expr(out, args[i]);
        emit_push(out, "$v0");
    }
    for (i = n; i-- > 0; ) {
        emit_pop(out, call_regs[i]);
    }
    fprintf(out, "    jal %s\n", helper);
    fprintf(out, "    nop\n");
}

static void emit_expr(FILE *out, const Expr *expr)
{
    switch (expr->kind) {
    case EXPR_INT:
        fprintf(out, "    %s $v0, %lld\n", li_op, expr->int_value);
        break;

    case EXPR_STRING:
        fprintf(out, "    %s $v0, str_%zu\n", la_op, expr->string_index);
        break;

    case EXPR_IDENT:
        if (expr_is_aggregate(expr)) {
            emit_aggregate_addr(out, expr, "$v0");
            break;
        }
        emit_load(out, expr);
        break;

    case EXPR_MOVE:
        emit_load(out, expr);
        break;

    case EXPR_INDEX: {
        if (expr->base_is_vec) {
            /* Rejected by validation. */
            break;
        }
        emit_aggregate_addr(out, expr, "$t1");
        if (expr->type == TYPE_STRUCT) {
            fprintf(out, "    move $v0, $t1\n");
        } else {
            emit_load_addr(out, expr->elem_size, expr->endian,
                           expr->elem_size * 8);
        }
        break;
    }

    case EXPR_ALLOC:
        emit_expr(out, expr->sub);       /* requested size */
        fprintf(out, "    move $t0, $v0\n");
        fprintf(out, "    bltz $t0, __ess_arena_overflow\n");
        fprintf(out, "    nop\n");
        fprintf(out, "    %s $t1, -%zu($fp)\n", ld_op,
                slot_offset(expr->used_slot));
        fprintf(out, "    %s $t2, -%zu($fp)\n", ld_op,
                slot_offset(expr->base_slot));
        fprintf(out, "    %s $t3, %lld\n", li_op, expr->capacity);
        fprintf(out, "    %s $t3, $t3, $t1\n", sub_op);   /* remaining */
        fprintf(out, "    bltz $t3, __ess_arena_overflow\n");
        fprintf(out, "    nop\n");
        fprintf(out, "    slt $t4, $t3, $t0\n");          /* remaining < size */
        fprintf(out, "    bnez $t4, __ess_arena_overflow\n");
        fprintf(out, "    nop\n");
        fprintf(out, "    %s $v0, $t2, $t1\n", add_op);   /* base + used */
        fprintf(out, "    %s $t1, $t1, $t0\n", add_op);
        fprintf(out, "    %s $t1, -%zu($fp)\n", sd_op,
                slot_offset(expr->used_slot));
        break;

    case EXPR_BINARY: {
        emit_expr(out, expr->sub);       /* left */
        emit_push(out, "$v0");
        emit_expr(out, expr->right);     /* right */
        fprintf(out, "    move $t0, $v0\n");
        emit_pop(out, "$v0");
        /* $v0 = left, $t0 = right */
        if (expr->op == BINOP_ADD) {
            fprintf(out, "    %s $v0, $v0, $t0\n", add_op);
        } else if (expr->op == BINOP_SUB) {
            fprintf(out, "    %s $v0, $v0, $t0\n", sub_op);  /* v0 - t0 */
            /* MIPS subu v0,v0,t0 computes v0 - t0; that is what we want. */
        } else if (expr->op == BINOP_MUL) {
            fprintf(out, "    %s $v0, $t0\n", mult_op);      /* hi/lo = v0*t0 */
            fprintf(out, "    mflo $v0\n");
        } else if (expr->op == BINOP_DIV) {
            fprintf(out, "    %s $zero, $v0, $t0\n", div_op);/* lo=v0/t0 hi=v0%%t0 */
            fprintf(out, "    mflo $v0\n");
        } else if (expr->op == BINOP_MOD) {
            fprintf(out, "    %s $zero, $v0, $t0\n", div_op);
            fprintf(out, "    mfhi $v0\n");
        } else if (expr->op == BINOP_SHL) {
            fprintf(out, "    %s $v0, $v0, $t0\n", sllv_op);
        } else if (expr->op == BINOP_SHR) {
            fprintf(out, "    %s $v0, $v0, $t0\n", srlv_op);
        } else if (expr->op == BINOP_AND) {
            fprintf(out, "    and $v0, $v0, $t0\n");
        } else if (expr->op == BINOP_OR) {
            fprintf(out, "    or $v0, $v0, $t0\n");
        } else if (expr->op == BINOP_XOR) {
            fprintf(out, "    xor $v0, $v0, $t0\n");
        } else if (expr->op == BINOP_EQ) {
            fprintf(out, "    xor $v0, $v0, $t0\n");
            fprintf(out, "    sltiu $v0, $v0, 1\n");
        } else if (expr->op == BINOP_NE) {
            fprintf(out, "    xor $v0, $v0, $t0\n");
            fprintf(out, "    sltu $v0, $zero, $v0\n");
        } else if (expr->op == BINOP_LT) {
            fprintf(out, "    slt $v0, $v0, $t0\n");
        } else if (expr->op == BINOP_LE) {
            fprintf(out, "    slt $t1, $t0, $v0\n");   /* t0 < v0 */
            fprintf(out, "    xori $v0, $t1, 1\n");    /* !(t0 < v0) = v0 <= t0 */
        } else if (expr->op == BINOP_GT) {
            fprintf(out, "    slt $v0, $t0, $v0\n");   /* t0 < v0 = v0 > t0 */
        } else if (expr->op == BINOP_GE) {
            fprintf(out, "    slt $t1, $v0, $t0\n");   /* v0 < t0 */
            fprintf(out, "    xori $v0, $t1, 1\n");
        }
        break;
    }

    case EXPR_UNARY:
        emit_expr(out, expr->sub);
        if (expr->op == UNOP_NEG) {
            fprintf(out, "    %s $v0, $zero, $v0\n", sub_op);
        } else if (expr->op == UNOP_NOT) {
            fprintf(out, "    sltiu $v0, $v0, 1\n");
        } else {
            fprintf(out, "    nor $v0, $v0, $zero\n");
        }
        break;

    case EXPR_CALL:
        emit_user_call(out, expr->name, expr->args, expr->arg_count);
        break;

    case EXPR_STRUCT_LIT:
    case EXPR_ARRAY_LIT:
        /* Aggregate literals are flattened into STMT_LET initializers. */
        break;

    case EXPR_SIZEOF:
        fprintf(out, "    %s $v0, %u\n", li_op, (unsigned int)expr->type_size);
        break;

    case EXPR_BITPACK: {
        const BitStruct *layout = expr->layout;
        size_t value_index = 0;
        size_t cursor = 0;
        size_t i;
        int big = expr->endian == ENDIAN_BIG;

        fprintf(out, "    %s $v0, 0\n", li_op);
        if (layout == NULL) {
            break;
        }
        for (i = 0; i < layout->field_count; ++i) {
            const BitField *field = &layout->fields[i];
            size_t shift;
            unsigned long long mask;

            if (field->is_pad) {
                cursor += (size_t)field->width;
                continue;
            }
            if (value_index >= expr->item_count) {
                break;
            }
            shift = big ? (size_t)layout->total_bits - cursor - (size_t)field->width
                        : cursor;
            emit_push(out, "$v0");
            emit_expr(out, expr->items[value_index]);
            fprintf(out, "    move $t0, $v0\n");
            mask = field->width >= 64 ? ~0ULL : ((1ULL << field->width) - 1ULL);
            if (!is_64) {
                mask &= 0xFFFFFFFFULL;
            }
            fprintf(out, "    %s $t1, 0x%llX\n", li_op, mask);
            fprintf(out, "    and $t0, $t0, $t1\n");
            if (shift > 0) {
                fprintf(out, "    %s $t0, $t0, %zu\n", sll_op, shift);
            }
            emit_pop(out, "$v0");
            fprintf(out, "    or $v0, $v0, $t0\n");
            cursor += (size_t)field->width;
            ++value_index;
        }
        break;
    }

    case EXPR_FIELD:
        if (expr->field_is_meta) {
            fprintf(out, "    %s $v0, -%zu($fp)\n", ld_op, slot_offset(expr->slot));
            fprintf(out, "    %s $v0, 0($v0)\n", ld_op);
            break;
        }
        emit_aggregate_addr(out, expr, "$t1");
        if (expr->type == TYPE_STRUCT || expr->array_count > 0) {
            fprintf(out, "    move $v0, $t1\n");
        } else {
            emit_load_addr(out, (int)expr->elem_size, expr->endian,
                           expr->width);
        }
        break;

    case EXPR_BUILTIN: {
        const char *helper = NULL;

        if (strcmp(expr->name, "argc") == 0) {
            fprintf(out, "    %s $t0, ess_argc\n", la_op);
            fprintf(out, "    %s $v0, 0($t0)\n", ld_op);
            break;
        }
        if (strcmp(expr->name, "argv") == 0) {
            emit_expr(out, expr->args[0]);
            fprintf(out, "    move $t0, $v0\n");
            fprintf(out, "    %s $t1, ess_argv\n", la_op);
            fprintf(out, "    %s $t1, 0($t1)\n", ld_op);
            /* argv element stride is pointer-sized */
            if (is_64) {
                fprintf(out, "    dsll $t0, $t0, 3\n");
            } else {
                fprintf(out, "    sll $t0, $t0, 2\n");
            }
            fprintf(out, "    %s $t1, $t1, $t0\n", add_op);
            fprintf(out, "    %s $v0, 0($t1)\n", ld_op);
            break;
        }
        if (strcmp(expr->name, "rdtsc") == 0 ||
            strcmp(expr->name, "vec_new") == 0) {
            fprintf(out, "    %s $v0, 0\n", li_op);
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

        if (helper != NULL) {
            emit_call_args(out, expr->args, expr->arg_count, helper);
        } else {
            fprintf(out, "    %s $v0, -1\n", li_op);
        }
        break;
    }
    }
}

static void emit_epilogue(FILE *out)
{
    fprintf(out, "    move $sp, $fp\n");
    fprintf(out, "    %s $fp, 0($sp)\n", ld_op);
    fprintf(out, "    %s $ra, %d($sp)\n", ld_op, slot_bytes == 8 ? 8 : 8);
    emit_sp_adjust(out, 16);
    fprintf(out, "    jr $ra\n");
    fprintf(out, "    nop\n");
}

static void emit_branch_false(FILE *out, const Expr *cond, const char *label)
{
    emit_expr(out, cond);
    fprintf(out, "    beqz $v0, %s\n", label);
    fprintf(out, "    nop\n");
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
                fprintf(out, "    %s $t0, 0\n", li_op);
                fprintf(out, "    %s $t0, -%zu($fp)\n", sd_op,
                        slot_offset(stmt->slot + stmt->block_slots - k - 1));
            }
            for (k = 0; k < stmt->init_count; ++k) {
                fprintf(out, "    %s $t1, $fp, -%zu\n", addi_op,
                        slot_offset(stmt->slot + stmt->block_slots - 1));
                if (stmt->inits[k].offset > 0) {
                    fprintf(out, "    %s $t1, $t1, %zu\n", addi_op,
                            stmt->inits[k].offset);
                }
                emit_push(out, "$t1");
                emit_expr(out, stmt->inits[k].value);
                emit_pop(out, "$t1");
                emit_store_v0(out, stmt->inits[k].elem_size,
                              stmt->inits[k].endian, stmt->inits[k].width);
            }
            break;
        }
        /* fall through */
    case STMT_ASSIGN:
        if (stmt->kind == STMT_ASSIGN && stmt->field != NULL) {
            if (stmt->base_is_ptr) {
                if (stmt->reg_name != NULL) {
                    fprintf(out, "    move $t1, $%s\n", stmt->reg_name);
                } else {
                    fprintf(out, "    %s $t1, -%zu($fp)\n", ld_op,
                            slot_offset(stmt->slot));
                }
            } else {
                fprintf(out, "    %s $t1, $fp, -%zu\n", addi_op,
                        slot_offset(stmt->slot + stmt->block_slots - 1));
            }
            if (stmt->field_offset > 0) {
                fprintf(out, "    %s $t1, $t1, %zu\n", addi_op,
                        stmt->field_offset);
            }
            emit_push(out, "$t1");
            emit_expr(out, &stmt->value);
            emit_pop(out, "$t1");
            emit_store_v0(out, stmt->elem_size, stmt->endian, stmt->width);
            break;
        }
        emit_expr(out, &stmt->value);
        if (stmt->type != TYPE_PTR &&
            endian_needs_swap(stmt->endian, stmt->width)) {
            int bytes = stmt->width <= 8 ? 1
                      : (stmt->width <= 16 ? 2
                      : (stmt->width <= 32 ? 4 : 8));
            emit_byte_swap(out, "$v0", bytes);
        }
        if (stmt->reg_name != NULL) {
            fprintf(out, "    move $%s, $v0\n", stmt->reg_name);
        } else {
            fprintf(out, "    %s $v0, -%zu($fp)\n", sd_op,
                    slot_offset(stmt->slot));
        }
        break;

    case STMT_REG:
        emit_expr(out, &stmt->value);
        if (stmt->type != TYPE_PTR &&
            endian_needs_swap(stmt->endian, stmt->width)) {
            int bytes = stmt->width <= 8 ? 1
                      : (stmt->width <= 16 ? 2
                      : (stmt->width <= 32 ? 4 : 8));
            emit_byte_swap(out, "$v0", bytes);
        }
        fprintf(out, "    move $%s, $v0\n", stmt->reg_name);
        break;

    case STMT_VEC_PUSH:
        break;

    case STMT_INDEX_SET:
        if (stmt->base_is_array) {
            fprintf(out, "    %s $t1, $fp, -%zu\n", addi_op,
                    slot_offset(stmt->slot + stmt->block_slots - 1));
        } else if (stmt->reg_name != NULL) {
            fprintf(out, "    move $t1, $%s\n", stmt->reg_name);
        } else {
            fprintf(out, "    %s $t1, -%zu($fp)\n", ld_op,
                    slot_offset(stmt->slot));
        }
        emit_push(out, "$t1");
        emit_expr(out, &stmt->index);
        fprintf(out, "    move $t0, $v0\n");
        emit_pop(out, "$t1");
        if (stmt->stride > 1) {
            fprintf(out, "    %s $t2, %zu\n", li_op, stmt->stride);
            fprintf(out, "    mult $t0, $t2\n");
            fprintf(out, "    mflo $t0\n");
        }
        fprintf(out, "    %s $t1, $t1, $t0\n", add_op);
        if (stmt->field != NULL && stmt->field_offset > 0) {
            fprintf(out, "    %s $t1, $t1, %zu\n", addi_op,
                    stmt->field_offset);
        }
        emit_push(out, "$t1");
        emit_expr(out, &stmt->value);
        emit_pop(out, "$t1");
        emit_store_v0(out, stmt->elem_size, stmt->endian, stmt->width);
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
        Expr *argv[8];
        size_t n = stmt->arg_count;
        size_t a;
        if (stmt->user_call) {
            Expr **user_argv = NULL;
            if (stmt->arg_count > 0) {
                user_argv = (Expr **)ess_malloc(stmt->arg_count * sizeof(*user_argv));
                for (a = 0; a < stmt->arg_count; ++a) {
                    user_argv[a] = &stmt->args[a];
                }
            }
            emit_user_call(out, stmt->name, user_argv, stmt->arg_count);
            free(user_argv);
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
        if (n > 8) n = 8;
        for (a = 0; a < n; ++a) {
            argv[a] = &stmt->args[a];
        }
        emit_call_args(out, argv, stmt->arg_count > 8 ? 8 : stmt->arg_count, helper);
        break;
    }

    case STMT_ASSERT:
        /* The analyzer lowers assert into if + sys_write + sys_exit. */
        break;

    case STMT_RET:
        emit_expr(out, &stmt->value);
        emit_epilogue(out);
        break;

    case STMT_BLOCK:
    case STMT_HIGH:
    case STMT_LOW:
        if (stmt->stack_bytes > 0) {
            emit_sp_adjust(out, -(long long)stmt->stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->stack_bytes > 0) {
            emit_sp_adjust(out, (long long)stmt->stack_bytes);
        }
        break;

    case STMT_SESSION:
    case STMT_ARENA:
        emit_sp_adjust(out, -(long long)stmt->stack_bytes);
        fprintf(out, "    %s $a0, %lld\n", li_op, stmt->capacity);
        fprintf(out, "    jal ess_arena_create\n");
        fprintf(out, "    nop\n");
        fprintf(out, "    %s $v0, -%zu($fp)\n", sd_op, slot_offset(stmt->base_slot));
        fprintf(out, "    %s $zero, -%zu($fp)\n", sd_op, slot_offset(stmt->used_slot));
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        fprintf(out, "    %s $a0, -%zu($fp)\n", ld_op, slot_offset(stmt->base_slot));
        fprintf(out, "    jal ess_arena_destroy\n");
        fprintf(out, "    nop\n");
        fprintf(out, "    %s $zero, -%zu($fp)\n", sd_op, slot_offset(stmt->base_slot));
        fprintf(out, "    %s $zero, -%zu($fp)\n", sd_op, slot_offset(stmt->used_slot));
        emit_sp_adjust(out, (long long)stmt->stack_bytes);
        break;

    case STMT_IF: {
        unsigned long id = ++label_counter;
        char otherwise[32];
        char end[32];
        snprintf(otherwise, sizeof(otherwise), ".Lif_else_%lu", id);
        snprintf(end, sizeof(end), ".Lif_end_%lu", id);
        emit_branch_false(out, &stmt->cond, stmt->else_count > 0 ? otherwise : end);
        if (stmt->then_stack_bytes > 0) {
            emit_sp_adjust(out, -(long long)stmt->then_stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->then_stack_bytes > 0) {
            emit_sp_adjust(out, (long long)stmt->then_stack_bytes);
        }
        if (stmt->else_count > 0) {
            fprintf(out, "    j %s\n", end);
            fprintf(out, "    nop\n");
            fprintf(out, "%s:\n", otherwise);
            if (stmt->else_stack_bytes > 0) {
                emit_sp_adjust(out, -(long long)stmt->else_stack_bytes);
            }
            for (i = 0; i < stmt->else_count; ++i) {
                emit_stmt(out, &stmt->else_body[i]);
            }
            if (stmt->else_stack_bytes > 0) {
                emit_sp_adjust(out, (long long)stmt->else_stack_bytes);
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
        if (stmt->stack_bytes > 0) {
            emit_sp_adjust(out, -(long long)stmt->stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->stack_bytes > 0) {
            emit_sp_adjust(out, (long long)stmt->stack_bytes);
        }
        fprintf(out, "    j %s\n", start);
        fprintf(out, "    nop\n");
        fprintf(out, "%s:\n", end);
        break;
    }

    case STMT_SWITCH: {
        unsigned long id = ++label_counter;
        char end[32];
        int default_index = -1;
        snprintf(end, sizeof(end), ".Lswitch_end_%lu", id);
        emit_expr(out, &stmt->cond);
        for (i = 0; i < stmt->case_count; ++i) {
            if (stmt->cases[i].is_default) {
                default_index = (int)i;
                continue;
            }
            fprintf(out, "    %s $t0, %lld\n", li_op, stmt->cases[i].value);
            fprintf(out, "    beq $v0, $t0, .Lswitch_case_%lu_%zu\n", id, i);
            fprintf(out, "    nop\n");
        }
        if (default_index >= 0) {
            fprintf(out, "    j .Lswitch_default_%lu\n", id);
        } else {
            fprintf(out, "    j %s\n", end);
        }
        fprintf(out, "    nop\n");
        for (i = 0; i < stmt->case_count; ++i) {
            if (stmt->cases[i].is_default) {
                fprintf(out, ".Lswitch_default_%lu:\n", id);
            } else {
                fprintf(out, ".Lswitch_case_%lu_%zu:\n", id, i);
            }
            if (stmt->cases[i].stack_bytes > 0) {
                emit_sp_adjust(out, -(long long)stmt->cases[i].stack_bytes);
            }
            {
                size_t s;
                for (s = 0; s < stmt->cases[i].body_count; ++s) {
                    emit_stmt(out, &stmt->cases[i].body[s]);
                }
            }
            if (stmt->cases[i].stack_bytes > 0) {
                emit_sp_adjust(out, (long long)stmt->cases[i].stack_bytes);
            }
            fprintf(out, "    j %s\n", end);
            fprintf(out, "    nop\n");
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
    /* Save return address + frame pointer; reserve function slots. */
    emit_sp_adjust(out, -16);
    fprintf(out, "    %s $ra, 8($sp)\n", sd_op);
    fprintf(out, "    %s $fp, 0($sp)\n", sd_op);
    fprintf(out, "    move $fp, $sp\n");
    if (function->stack_bytes > 0) {
        emit_sp_adjust(out, -(long long)function->stack_bytes);
    }
    /* Materialize parameters: $a0-$a3 first, then stack arguments above the
     * saved frame record. */
    for (i = 0; i < function->param_count; ++i) {
        if (i < 4) {
            fprintf(out, "    %s $a%zu, -%zu($fp)\n", sd_op, i, slot_offset(i));
        } else {
            fprintf(out, "    %s $t0, %zu($fp)\n", ld_op,
                    16 + (i - 4) * (size_t)slot_bytes);
            fprintf(out, "    %s $t0, -%zu($fp)\n", sd_op, slot_offset(i));
        }
    }
    for (i = 0; i < function->body_count; ++i) {
        emit_stmt(out, &function->body[i]);
    }
    fprintf(out, "    %s $v0, 0\n", li_op);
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

static int check_expr_supported(const Expr *expr, char *err, size_t err_size)
{
    size_t i;

    if (expr == NULL) {
        return 1;
    }
    if (expr->type == TYPE_STR || expr->type == TYPE_VEC ||
        (expr->kind == EXPR_BINARY && expr->str_concat) ||
        (expr->kind == EXPR_FIELD && expr->field_is_meta)) {
        snprintf(err, err_size, "high-level constructs are not supported by %s",
                 is_64 ? "mips64" : "mips32");
        return 0;
    }
    if (!is_64 &&
        ((expr->elem_size == 8 &&
          (expr->kind == EXPR_INDEX || expr->kind == EXPR_ALLOC ||
           expr->kind == EXPR_BINARY || expr->kind == EXPR_BITPACK ||
           (expr->kind == EXPR_FIELD && !expr->field_is_meta &&
            expr->struct_def == NULL))) ||
         (expr->width > 32 && endian_needs_swap(expr->endian, expr->width)))) {
        snprintf(err, err_size, "64-bit value is not supported by mips32");
        return 0;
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
        snprintf(err, err_size, "high-level constructs are not supported by %s",
                 is_64 ? "mips64" : "mips32");
        return 0;
    }
    if (!is_64 &&
        ((stmt->elem_size == 8 &&
          (stmt->kind == STMT_INDEX_SET ||
           (stmt->kind == STMT_ASSIGN && stmt->field != NULL))) ||
         (stmt->width > 32 && endian_needs_swap(stmt->endian, stmt->width)))) {
        snprintf(err, err_size, "64-bit value is not supported by mips32");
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

static void emit_overflow_alias(FILE *out)
{
    fprintf(out, "__ess_arena_overflow:\n");
    fprintf(out, "    j ess_arena_overflow\n");
    fprintf(out, "    nop\n");
}

static int codegen_mips_common(FILE *out, const Program *program, int is_64bit,
                               char *err, size_t err_size)
{
    size_t i;
    const char *name = is_64bit ? "mips64" : "mips32";

    is_64 = is_64bit;
    slot_bytes = is_64 ? 8 : 4;

    if (is_64) {
        ld_op = "ld"; sd_op = "sd";
        add_op = "daddu"; sub_op = "dsubu"; addi_op = "daddiu";
        li_op = "dli"; la_op = "dla";
        sll_op = "dsll"; srl_op = "dsrl";
        sllv_op = "dsllv"; srlv_op = "dsrlv";
        mult_op = "dmult"; div_op = "ddiv";
    } else {
        ld_op = "lw"; sd_op = "sw";
        add_op = "addu"; sub_op = "subu"; addi_op = "addiu";
        li_op = "li"; la_op = "la";
        sll_op = "sll"; srl_op = "srl";
        sllv_op = "sllv"; srlv_op = "srlv";
        mult_op = "mult"; div_op = "div";
    }

    for (i = 0; i < program->function_count; ++i) {
        size_t s;
        for (s = 0; s < program->functions[i].body_count; ++s) {
            if (!check_stmt_supported(&program->functions[i].body[s], err, err_size)) {
                return 0;
            }
        }
    }

    label_counter = 0;
    fprintf(out, "/* Generated by essc -- E// %s backend */\n", name);
    fprintf(out, ".set noreorder\n");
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

int codegen_mips32(FILE *out, const Program *program, char *err, size_t err_size)
{
    return codegen_mips_common(out, program, 0, err, err_size);
}

int codegen_mips64(FILE *out, const Program *program, char *err, size_t err_size)
{
    return codegen_mips_common(out, program, 1, err, err_size);
}

void codegen_mips_set_little_endian(int little_endian)
{
    target_little_endian = little_endian ? 1 : 0;
}
