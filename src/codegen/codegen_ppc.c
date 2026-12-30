#include "codegen_ppc.h"

#include "common.h"
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* PowerPC32/PowerPC64 value model: r3 is the accumulator and return value,
 * r3-r10 carry call arguments, r4-r7 are scratch, r1 is the stack pointer,
 * r31 is the frame pointer, lr holds the return address. Target byte order
 * is big-endian; le_* values are byte-reversed at storage boundaries. */

static unsigned long label_counter;
static int is_64;
static int target_little_endian;
static int slot_bytes;
static int frame_size;

static const char *ld_op;   /* word/dword load */
static const char *st_op;   /* word/dword store */
static const char *lr_op;   /* link-register load */
static const char *sr_op;   /* link-register store */
static const char *addi_op;
static const char *add_op;
static const char *sub_op;
static const char *mull_op;
static const char *div_op;
static const char *shl_op;
static const char *shr_op;
static const char *cmp_op;
static const char *cmpi_op;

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
    /* addi takes a signed 16-bit immediate. */
    if (delta >= -32768 && delta <= 32767) {
        fprintf(out, "    %s r1, r1, %lld\n", addi_op, delta);
    } else {
        fprintf(out, "    li r4, %lld\n", delta);
        fprintf(out, "    %s r1, r1, r4\n", add_op);
    }
}

static void emit_push(FILE *out, const char *reg)
{
    emit_sp_adjust(out, -slot_bytes);
    fprintf(out, "    %s %s, 0(r1)\n", st_op, reg);
}

static void emit_pop(FILE *out, const char *reg)
{
    fprintf(out, "    %s %s, 0(r1)\n", ld_op, reg);
    emit_sp_adjust(out, slot_bytes);
}

/* Materialize the address of a symbol in reg. PowerPC `la` pseudo forms
 * take a base register; use lis + addi with @ha/@l relocation pairs. */
static void emit_load_address(FILE *out, const char *reg, const char *sym)
{
    fprintf(out, "    lis %s, %s@ha\n", reg, sym);
    fprintf(out, "    %s %s, %s, %s@l\n", addi_op, reg, reg, sym);
}

static void emit_expr(FILE *out, const Expr *expr);   /* result in r3 */

/* E//-to-E// call sequence for user-defined functions. Arguments are
 * evaluated left to right into a 16-byte-aligned outgoing area; r3-r10 carry
 * the first eight (PowerPC ELF ABI) and the rest stay on the stack. */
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
        fprintf(out, "    %s r3, %zu(r1)\n", st_op, i * (size_t)slot_bytes);
    }
    for (i = 0; i < arg_count && i < 8; ++i) {
        fprintf(out, "    %s r%zu, %zu(r1)\n", ld_op, i + 3,
                i * (size_t)slot_bytes);
    }
    for (i = 8; i < arg_count; ++i) {
        fprintf(out, "    %s r11, %zu(r1)\n", ld_op, i * (size_t)slot_bytes);
        fprintf(out, "    %s r11, %zu(r1)\n", st_op,
                (i - 8) * (size_t)slot_bytes);
    }
    fprintf(out, "    bl %s\n", name);
    if (frame > 0) {
        emit_sp_adjust(out, (long long)frame);
    }
}

/* Reverse the low `bytes` bytes of `reg`. Clobbers r4-r7. */
static void emit_byte_swap(FILE *out, const char *reg, int bytes)
{
    unsigned long id = ++label_counter;
    char start[32];

    if (bytes <= 1) {
        return;
    }
    snprintf(start, sizeof(start), ".Lswap_%lu", id);

    /* Shuffle through r3 like the other backends. */
    if (strcmp(reg, "r3") != 0) {
        fprintf(out, "    mr r3, %s\n", reg);
    }
    fprintf(out, "    mr r4, r3\n");      /* source, shifting right */
    fprintf(out, "    li r5, 0\n");       /* output accumulator */
    fprintf(out, "    li r6, 0\n");       /* byte counter */
    fprintf(out, "%s:\n", start);
    fprintf(out, "    clrlwi r7, r4, 24\n"); /* low byte */
    if (is_64) {
        fprintf(out, "    sldi r5, r5, 8\n");
        fprintf(out, "    srdi r4, r4, 8\n");
    } else {
        fprintf(out, "    slwi r5, r5, 8\n");
        fprintf(out, "    srwi r4, r4, 8\n");
    }
    fprintf(out, "    or r5, r5, r7\n");
    fprintf(out, "    addi r6, r6, 1\n");
    fprintf(out, "    %s r6, %d\n", cmpi_op, bytes);
    fprintf(out, "    blt %s\n", start);   /* loop while count < bytes */
    fprintf(out, "    mr r3, r5\n");
    if (strcmp(reg, "r3") != 0) {
        fprintf(out, "    mr %s, r3\n", reg);
    }
}


static int expr_is_aggregate(const Expr *expr)
{
    return expr->array_count > 0 || expr->type == TYPE_STRUCT;
}

/* Aggregate address into r11, then copied to dest. */
static void emit_aggregate_addr(FILE *out, const Expr *expr, const char *dest)
{
    if (expr->kind == EXPR_IDENT) {
        if (expr->reg_name != NULL) {
            fprintf(out, "    mr r11, %s\n", expr->reg_name);
        } else if (slot_offset(expr->slot + expr->block_slots - 1) <= 32767) {
            fprintf(out, "    %s r11, r31, -%zu\n", addi_op,
                    slot_offset(expr->slot + expr->block_slots - 1));
        } else {
            fprintf(out, "    li r11, %zu\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
            fprintf(out, "    %s r11, r31, r11\n", sub_op);
        }
    } else if (expr->kind == EXPR_INDEX) {
        if (expr->reg_name != NULL) {
            fprintf(out, "    mr r11, %s\n", expr->reg_name);
        } else if (expr->base_is_array) {
            fprintf(out, "    %s r11, r31, -%zu\n", addi_op,
                    slot_offset(expr->slot + expr->block_slots - 1));
        } else {
            fprintf(out, "    %s r11, -%zu(r31)\n", ld_op, slot_offset(expr->slot));
        }
        emit_push(out, "r11");
        emit_expr(out, expr->sub);
        fprintf(out, "    mr r4, r3\n");
        emit_pop(out, "r11");
        if (expr->stride > 1) {
            fprintf(out, "    mulli r4, r4, %zu\n", expr->stride);
        }
        fprintf(out, "    %s r11, r11, r4\n", add_op);
    } else if (expr->kind == EXPR_FIELD) {
        if (expr->sub != NULL) {
            if (expr->reg_name != NULL) {
                fprintf(out, "    mr r11, %s\n", expr->reg_name);
            } else if (expr->base_is_array) {
                fprintf(out, "    %s r11, r31, -%zu\n", addi_op,
                        slot_offset(expr->slot + expr->block_slots - 1));
            } else {
                fprintf(out, "    %s r11, -%zu(r31)\n", ld_op,
                        slot_offset(expr->slot));
            }
            emit_push(out, "r11");
            emit_expr(out, expr->sub);
            fprintf(out, "    mr r4, r3\n");
            emit_pop(out, "r11");
            if (expr->stride > 1) {
                fprintf(out, "    mulli r4, r4, %zu\n", expr->stride);
            }
            fprintf(out, "    %s r11, r11, r4\n", add_op);
        } else if (expr->base_is_ptr) {
            if (expr->reg_name != NULL) {
                fprintf(out, "    mr r11, %s\n", expr->reg_name);
            } else {
                fprintf(out, "    %s r11, -%zu(r31)\n", ld_op,
                        slot_offset(expr->slot));
            }
        } else {
            fprintf(out, "    %s r11, r31, -%zu\n", addi_op,
                    slot_offset(expr->slot + expr->block_slots - 1));
        }
        if (expr->field_offset > 0) {
            fprintf(out, "    %s r11, r11, %zu\n", addi_op, expr->field_offset);
        }
    }
    if (strcmp(dest, "r11") != 0) {
        fprintf(out, "    mr %s, r11\n", dest);
    }
}

static void emit_load_addr(FILE *out, int bytes, int endian, int width)
{
    if (bytes == 1) {
        fprintf(out, "    lbz r3, 0(r11)\n");
    } else if (bytes == 2) {
        fprintf(out, "    lhz r3, 0(r11)\n");
    } else if (bytes == 4) {
        fprintf(out, "    lwz r3, 0(r11)\n");
    } else {
        fprintf(out, "    ld r3, 0(r11)\n");
    }
    if (endian_needs_swap(endian, width)) {
        emit_byte_swap(out, "r3", bytes);
    }
}

static void emit_store_r3(FILE *out, int bytes, int endian, int width)
{
    if (endian_needs_swap(endian, width)) {
        emit_byte_swap(out, "r3", bytes);
    }
    if (bytes == 1) {
        fprintf(out, "    stb r3, 0(r11)\n");
    } else if (bytes == 2) {
        fprintf(out, "    sth r3, 0(r11)\n");
    } else if (bytes == 4) {
        fprintf(out, "    stw r3, 0(r11)\n");
    } else {
        fprintf(out, "    std r3, 0(r11)\n");
    }
}

static void emit_load(FILE *out, const Expr *expr)   /* result in r3 */
{
    if (expr->reg_name != NULL) {
        fprintf(out, "    mr r3, %s\n", expr->reg_name);
    } else {
        fprintf(out, "    %s r3, -%zu(r31)\n", ld_op, slot_offset(expr->slot));
    }
    if (expr->type != TYPE_PTR &&
        endian_needs_swap(expr->endian, expr->width)) {
        int bytes = expr->width <= 8 ? 1
                  : (expr->width <= 16 ? 2
                  : (expr->width <= 32 ? 4 : 8));
        emit_byte_swap(out, "r3", bytes);
    }
}

/* Arguments land in r3..r10. */
static void emit_call_args(FILE *out, Expr *const *args, size_t arg_count,
                           const char *helper)
{
    static const char *const call_regs[8] = {
        "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10"
    };
    size_t n = arg_count < 8 ? arg_count : 8;
    size_t i;

    /* Evaluate in source order; pop in reverse order to restore registers. */
    if (arg_count > 8) {
        arg_count = 8;
    }
    n = arg_count;
    for (i = 0; i < n; ++i) {
        emit_expr(out, args[i]);
        emit_push(out, "r3");
    }
    for (i = n; i-- > 0; ) {
        emit_pop(out, call_regs[i]);
    }
    fprintf(out, "    bl %s\n", helper);
}

static void emit_expr(FILE *out, const Expr *expr)
{
    switch (expr->kind) {
    case EXPR_INT:
        if (expr->int_value >= -32768 && expr->int_value <= 32767) {
            fprintf(out, "    li r3, %lld\n", expr->int_value);
        } else {
            unsigned long long value = (unsigned long long)expr->int_value;
            unsigned int hi = (unsigned int)((value >> 16) & 0xFFFFULL);
            unsigned int lo = (unsigned int)(value & 0xFFFFULL);
            /* lis + ori materializes any 32-bit pattern without @ha
             * adjustment (ori does not sign-extend its immediate). */
            fprintf(out, "    lis r3, %u\n", hi);
            fprintf(out, "    ori r3, r3, %u\n", lo);
            if (is_64) {
                /* Sign-extend 32-bit source constants on PPC64; larger
                 * constants use GAS expansion when accepted by the target
                 * assembler. */
                if (expr->int_value >= -2147483647LL - 1 &&
                    expr->int_value <= 2147483647LL) {
                    fprintf(out, "    extsw r3, r3\n");
                }
            }
        }
        break;

    case EXPR_STRING: {
        char sym[32];
        snprintf(sym, sizeof(sym), "str_%zu", expr->string_index);
        emit_load_address(out, "r3", sym);
        break;
    }

    case EXPR_IDENT:
        if (expr_is_aggregate(expr)) {
            emit_aggregate_addr(out, expr, "r3");
            break;
        }
        emit_load(out, expr);
        break;

    case EXPR_MOVE:
        emit_load(out, expr);
        break;

    case EXPR_INDEX:
        if (expr->base_is_vec) {
            break;   /* rejected by validation */
        }
        emit_aggregate_addr(out, expr, "r11");
        if (expr->type == TYPE_STRUCT) {
            fprintf(out, "    mr r3, r11\n");
        } else {
            emit_load_addr(out, expr->elem_size, expr->endian,
                           expr->elem_size * 8);
        }
        break;

    case EXPR_ALLOC:
        emit_expr(out, expr->sub);       /* requested size */
        fprintf(out, "    mr r4, r3\n"); /* requested */
        /* requested must not be negative */
        if (is_64) {
            fprintf(out, "    cmpdi r4, 0\n");
        } else {
            fprintf(out, "    cmpwi r4, 0\n");
        }
        fprintf(out, "    blt __ess_arena_overflow\n");
        /* r5=used, r6=base, r7=remaining */
        fprintf(out, "    %s r5, -%zu(r31)\n", ld_op, slot_offset(expr->used_slot));
        fprintf(out, "    %s r6, -%zu(r31)\n", ld_op, slot_offset(expr->base_slot));
        fprintf(out, "    li r7, %lld\n", expr->capacity);
        fprintf(out, "    %s r7, r5, r7\n", sub_op);   /* r7 = capacity - used */
        /* remaining < requested */
        fprintf(out, "    %s r7, r4\n", cmp_op);
        fprintf(out, "    blt __ess_arena_overflow\n");
        /* result = base + used; used += requested */
        fprintf(out, "    %s r3, r6, r5\n", add_op);
        fprintf(out, "    %s r4, r5, r4\n", add_op);
        fprintf(out, "    %s r4, -%zu(r31)\n", st_op, slot_offset(expr->used_slot));
        break;

    case EXPR_BINARY: {
        emit_expr(out, expr->sub);       /* left */
        emit_push(out, "r3");
        emit_expr(out, expr->right);     /* right */
        fprintf(out, "    mr r4, r3\n"); /* right operand */
        emit_pop(out, "r3");             /* left operand */
        if (expr->op == BINOP_ADD) {
            fprintf(out, "    %s r3, r3, r4\n", add_op);
        } else if (expr->op == BINOP_SUB) {
            fprintf(out, "    %s r3, r4, r3\n", sub_op);   /* r3 - r4 */
        } else if (expr->op == BINOP_MUL) {
            fprintf(out, "    %s r3, r3, r4\n", mull_op);
        } else if (expr->op == BINOP_DIV) {
            fprintf(out, "    %s r3, r3, r4\n", div_op);
        } else if (expr->op == BINOP_MOD) {
            fprintf(out, "    mr r5, r3\n");
            fprintf(out, "    %s r3, r5, r4\n", div_op);   /* quotient */
            fprintf(out, "    %s r3, r3, r4\n", mull_op);  /* product */
            fprintf(out, "    %s r3, r3, r5\n", sub_op);   /* r5 - r3 = rem */
            /* subf computes rB - rA; r3,r3,r5 => r5 - r3. correct. */
        } else if (expr->op == BINOP_SHL) {
            fprintf(out, "    %s r3, r3, r4\n", shl_op);
        } else if (expr->op == BINOP_SHR) {
            fprintf(out, "    %s r3, r3, r4\n", shr_op);
        } else if (expr->op == BINOP_AND) {
            fprintf(out, "    and r3, r3, r4\n");
        } else if (expr->op == BINOP_OR) {
            fprintf(out, "    or r3, r3, r4\n");
        } else if (expr->op == BINOP_XOR) {
            fprintf(out, "    xor r3, r3, r4\n");
        } else {
            const char *jump = NULL;
            unsigned long id = ++label_counter;
            char true_label[32];
            char end_label[32];
            snprintf(true_label, sizeof(true_label), ".Lset_true_%lu", id);
            snprintf(end_label, sizeof(end_label), ".Lset_end_%lu", id);
            switch (expr->op) {
            case BINOP_EQ: jump = "beq"; break;
            case BINOP_NE: jump = "bne"; break;
            case BINOP_LT: jump = "blt"; break;
            case BINOP_LE: jump = "ble"; break;
            case BINOP_GT: jump = "bgt"; break;
            case BINOP_GE: jump = "bge"; break;
            default: jump = "beq"; break;
            }
            fprintf(out, "    %s r3, r4\n", cmp_op);   /* left vs right */
            fprintf(out, "    li r3, 0\n");
            fprintf(out, "    %s %s\n", jump, true_label);
            fprintf(out, "    b %s\n", end_label);
            fprintf(out, "%s:\n", true_label);
            fprintf(out, "    li r3, 1\n");
            fprintf(out, "%s:\n", end_label);
        }
        break;
    }

    case EXPR_UNARY:
        emit_expr(out, expr->sub);
        if (expr->op == UNOP_NEG) {
            fprintf(out, "    neg r3, r3\n");
        } else if (expr->op == UNOP_NOT) {
            unsigned long id = ++label_counter;
            fprintf(out, "    %s r3, 0\n", cmpi_op);
            fprintf(out, "    li r3, 0\n");
            fprintf(out, "    bne .Lnot_end_%lu\n", id);
            fprintf(out, "    li r3, 1\n");
            fprintf(out, ".Lnot_end_%lu:\n", id);
        } else {
            fprintf(out, "    nor r3, r3, r3\n");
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
        fprintf(out, "    li r3, %u\n", (unsigned int)expr->type_size);
        break;

    case EXPR_BITPACK: {
        const BitStruct *layout = expr->layout;
        size_t value_index = 0;
        size_t cursor = 0;
        size_t i;
        int big = expr->endian == ENDIAN_BIG;

        fprintf(out, "    li r3, 0\n");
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
            emit_push(out, "r3");
            emit_expr(out, expr->items[value_index]);
            fprintf(out, "    mr r4, r3\n");
            /* Keep the low field->width bits. clrlwi/clrldi clear `clear`
             * leading bits, where clear = word_bits - field_width. */
            if (field->width < (is_64 ? 64 : 32)) {
                unsigned int clear =
                    (is_64 ? 64u : 32u) - (unsigned int)field->width;
                if (is_64) {
                    fprintf(out, "    clrldi r4, r4, %u\n", clear);
                } else {
                    fprintf(out, "    clrlwi r4, r4, %u\n", clear);
                }
            }
            if (shift > 0) {
                if (is_64) {
                    fprintf(out, "    sldi r4, r4, %zu\n", shift);
                } else {
                    fprintf(out, "    slwi r4, r4, %zu\n", shift);
                }
            }
            emit_pop(out, "r3");
            fprintf(out, "    or r3, r3, r4\n");
            cursor += (size_t)field->width;
            ++value_index;
        }
        break;
    }

    case EXPR_FIELD:
        if (expr->field_is_meta) {
            fprintf(out, "    %s r3, -%zu(r31)\n", ld_op, slot_offset(expr->slot));
            fprintf(out, "    %s r3, 0(r3)\n", ld_op);
            break;
        }
        emit_aggregate_addr(out, expr, "r11");
        if (expr->type == TYPE_STRUCT || expr->array_count > 0) {
            fprintf(out, "    mr r3, r11\n");
        } else {
            emit_load_addr(out, (int)expr->elem_size, expr->endian,
                           expr->width);
        }
        break;

    case EXPR_BUILTIN: {
        const char *helper = NULL;

        if (strcmp(expr->name, "argc") == 0) {
            emit_load_address(out, "r3", "ess_argc");
            fprintf(out, "    %s r3, 0(r3)\n", ld_op);
            break;
        }
        if (strcmp(expr->name, "argv") == 0) {
            emit_expr(out, expr->args[0]);
            fprintf(out, "    mr r4, r3\n");
            emit_load_address(out, "r5", "ess_argv");
            fprintf(out, "    %s r5, 0(r5)\n", ld_op);
            if (is_64) {
                fprintf(out, "    sldi r4, r4, 3\n");
            } else {
                fprintf(out, "    slwi r4, r4, 2\n");
            }
            fprintf(out, "    %s r5, r5, r4\n", add_op);
            fprintf(out, "    %s r3, 0(r5)\n", ld_op);
            break;
        }
        if (strcmp(expr->name, "rdtsc") == 0 ||
            strcmp(expr->name, "vec_new") == 0) {
            fprintf(out, "    li r3, 0\n");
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
            fprintf(out, "    li r3, -1\n");
        }
        break;
    }
    }
}

static void emit_epilogue(FILE *out)
{
    fprintf(out, "    mr r1, r31\n");
    if (is_64) {
        fprintf(out, "    ld r0, 8(r1)\n");    /* saved LR */
        fprintf(out, "    ld r31, 16(r1)\n");  /* saved r31 */
    } else {
        fprintf(out, "    lwz r0, 4(r1)\n");
        fprintf(out, "    lwz r31, 8(r1)\n");
    }
    fprintf(out, "    mtlr r0\n");
    fprintf(out, "    %s r1, r1, %d\n", addi_op, frame_size);
    fprintf(out, "    blr\n");
}

static void emit_stmt(FILE *out, const Stmt *stmt);

/* Emits a branch to `label` when cond evaluates to zero. */
static void emit_branch_false_impl(FILE *out, const Expr *cond, const char *label)
{
    emit_expr(out, cond);
    if (is_64) {
        fprintf(out, "    cmpdi r3, 0\n");
    } else {
        fprintf(out, "    cmpwi r3, 0\n");
    }
    fprintf(out, "    beq %s\n", label);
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
                fprintf(out, "    li r3, 0\n");
                fprintf(out, "    %s r3, -%zu(r31)\n", st_op,
                        slot_offset(stmt->slot + stmt->block_slots - k - 1));
            }
            for (k = 0; k < stmt->init_count; ++k) {
                fprintf(out, "    %s r11, r31, -%zu\n", addi_op,
                        slot_offset(stmt->slot + stmt->block_slots - 1));
                if (stmt->inits[k].offset > 0) {
                    fprintf(out, "    %s r11, r11, %zu\n", addi_op,
                            stmt->inits[k].offset);
                }
                emit_push(out, "r11");
                emit_expr(out, stmt->inits[k].value);
                emit_pop(out, "r11");
                emit_store_r3(out, stmt->inits[k].elem_size,
                              stmt->inits[k].endian, stmt->inits[k].width);
            }
            break;
        }
        /* fall through */
    case STMT_ASSIGN:
        if (stmt->kind == STMT_ASSIGN && stmt->field != NULL) {
            if (stmt->base_is_ptr) {
                if (stmt->reg_name != NULL) {
                    fprintf(out, "    mr r11, %s\n", stmt->reg_name);
                } else {
                    fprintf(out, "    %s r11, -%zu(r31)\n", ld_op,
                            slot_offset(stmt->slot));
                }
            } else {
                fprintf(out, "    %s r11, r31, -%zu\n", addi_op,
                        slot_offset(stmt->slot + stmt->block_slots - 1));
            }
            if (stmt->field_offset > 0) {
                fprintf(out, "    %s r11, r11, %zu\n", addi_op,
                        stmt->field_offset);
            }
            emit_push(out, "r11");
            emit_expr(out, &stmt->value);
            emit_pop(out, "r11");
            emit_store_r3(out, stmt->elem_size, stmt->endian, stmt->width);
            break;
        }
        emit_expr(out, &stmt->value);
        if (stmt->type != TYPE_PTR &&
            endian_needs_swap(stmt->endian, stmt->width)) {
            int bytes = stmt->width <= 8 ? 1
                      : (stmt->width <= 16 ? 2
                      : (stmt->width <= 32 ? 4 : 8));
            emit_byte_swap(out, "r3", bytes);
        }
        if (stmt->reg_name != NULL) {
            fprintf(out, "    mr %s, r3\n", stmt->reg_name);
        } else {
            fprintf(out, "    %s r3, -%zu(r31)\n", st_op, slot_offset(stmt->slot));
        }
        break;

    case STMT_REG:
        emit_expr(out, &stmt->value);
        if (stmt->type != TYPE_PTR &&
            endian_needs_swap(stmt->endian, stmt->width)) {
            int bytes = stmt->width <= 8 ? 1
                      : (stmt->width <= 16 ? 2
                      : (stmt->width <= 32 ? 4 : 8));
            emit_byte_swap(out, "r3", bytes);
        }
        fprintf(out, "    mr %s, r3\n", stmt->reg_name);
        break;

    case STMT_VEC_PUSH:
        break;

    case STMT_INDEX_SET:
        if (stmt->base_is_array) {
            fprintf(out, "    %s r11, r31, -%zu\n", addi_op,
                    slot_offset(stmt->slot + stmt->block_slots - 1));
        } else if (stmt->reg_name != NULL) {
            fprintf(out, "    mr r11, %s\n", stmt->reg_name);
        } else {
            fprintf(out, "    %s r11, -%zu(r31)\n", ld_op,
                    slot_offset(stmt->slot));
        }
        emit_push(out, "r11");
        emit_expr(out, &stmt->index);
        fprintf(out, "    mr r4, r3\n");
        emit_pop(out, "r11");
        if (stmt->stride > 1) {
            fprintf(out, "    mulli r4, r4, %zu\n", stmt->stride);
        }
        fprintf(out, "    %s r11, r11, r4\n", add_op);
        if (stmt->field != NULL && stmt->field_offset > 0) {
            fprintf(out, "    %s r11, r11, %zu\n", addi_op,
                    stmt->field_offset);
        }
        emit_push(out, "r11");
        emit_expr(out, &stmt->value);
        emit_pop(out, "r11");
        emit_store_r3(out, stmt->elem_size, stmt->endian, stmt->width);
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
        fprintf(out, "    li r3, %lld\n", stmt->capacity);
        fprintf(out, "    bl ess_arena_create\n");
        fprintf(out, "    %s r3, -%zu(r31)\n", st_op, slot_offset(stmt->base_slot));
        /* clear used slot */
        fprintf(out, "    li r3, 0\n");
        if (is_64) {
            fprintf(out, "    std r3, -%zu(r31)\n", slot_offset(stmt->used_slot));
        } else {
            fprintf(out, "    stw r3, -%zu(r31)\n", slot_offset(stmt->used_slot));
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        fprintf(out, "    %s r3, -%zu(r31)\n", ld_op, slot_offset(stmt->base_slot));
        fprintf(out, "    bl ess_arena_destroy\n");
        fprintf(out, "    li r3, 0\n");
        if (is_64) {
            fprintf(out, "    std r3, -%zu(r31)\n", slot_offset(stmt->base_slot));
            fprintf(out, "    std r3, -%zu(r31)\n", slot_offset(stmt->used_slot));
        } else {
            fprintf(out, "    stw r3, -%zu(r31)\n", slot_offset(stmt->base_slot));
            fprintf(out, "    stw r3, -%zu(r31)\n", slot_offset(stmt->used_slot));
        }
        emit_sp_adjust(out, (long long)stmt->stack_bytes);
        break;

    case STMT_IF: {
        unsigned long id = ++label_counter;
        char otherwise[32];
        char end[32];
        snprintf(otherwise, sizeof(otherwise), ".Lif_else_%lu", id);
        snprintf(end, sizeof(end), ".Lif_end_%lu", id);
        emit_branch_false_impl(out, &stmt->cond, stmt->else_count > 0 ? otherwise : end);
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
            fprintf(out, "    b %s\n", end);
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
        emit_branch_false_impl(out, &stmt->cond, end);
        if (stmt->stack_bytes > 0) {
            emit_sp_adjust(out, -(long long)stmt->stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->stack_bytes > 0) {
            emit_sp_adjust(out, (long long)stmt->stack_bytes);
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
        emit_expr(out, &stmt->cond);
        for (i = 0; i < stmt->case_count; ++i) {
            if (stmt->cases[i].is_default) {
                default_index = (int)i;
                continue;
            }
            fprintf(out, "    li r4, %lld\n", stmt->cases[i].value);
            fprintf(out, "    %s r3, r4\n", is_64 ? "cmpdi" : "cmpwi");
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
    int prologue_store = is_64 ? 16 : 8;
    int local_off = is_64 ? 16 : 8;   /* header slots inside frame */

    (void)prologue_store;
    (void)local_off;

    frame_size = (int)((16 + function->stack_bytes + 15) & ~15);
    if (frame_size < 32) {
        frame_size = 32;
    }

    fprintf(out, "%s:\n", function->name);
    fprintf(out, "    mflr r0\n");
    if (is_64) {
        /* PPC64 stores/loads doublewords; keep offsets 4-aligned. */
    }
    emit_sp_adjust(out, -frame_size);
    if (is_64) {
        fprintf(out, "    std r0, 8(r1)\n");    /* saved LR */
        fprintf(out, "    std r31, 16(r1)\n");  /* saved r31 */
    } else {
        fprintf(out, "    stw r0, 4(r1)\n");
        fprintf(out, "    stw r31, 8(r1)\n");
    }
    fprintf(out, "    mr r31, r1\n");
    /* Materialize parameters: r3-r10 first, then stack arguments above the
     * callee frame. */
    for (i = 0; i < function->param_count; ++i) {
        if (i < 8) {
            fprintf(out, "    %s r%zu, -%zu(r31)\n", st_op, i + 3,
                    slot_offset(i));
        } else {
            fprintf(out, "    %s r3, %d(r31)\n", ld_op,
                    frame_size + (int)((i - 8) * (size_t)slot_bytes));
            fprintf(out, "    %s r3, -%zu(r31)\n", st_op, slot_offset(i));
        }
    }
    for (i = 0; i < function->body_count; ++i) {
        emit_stmt(out, &function->body[i]);
    }
    fprintf(out, "    li r3, 0\n");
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
                 is_64 ? "ppc64" : "ppc32");
        return 0;
    }
    if (!is_64 &&
        ((expr->elem_size == 8 &&
          (expr->kind == EXPR_INDEX || expr->kind == EXPR_ALLOC ||
           expr->kind == EXPR_BINARY || expr->kind == EXPR_BITPACK ||
           (expr->kind == EXPR_FIELD && !expr->field_is_meta &&
            expr->struct_def == NULL))) ||
         (expr->width > 32 && endian_needs_swap(expr->endian, expr->width)))) {
        snprintf(err, err_size, "64-bit value is not supported by ppc32");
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
                 is_64 ? "ppc64" : "ppc32");
        return 0;
    }
    if (!is_64 &&
        ((stmt->elem_size == 8 &&
          (stmt->kind == STMT_INDEX_SET ||
           (stmt->kind == STMT_ASSIGN && stmt->field != NULL))) ||
         (stmt->width > 32 && endian_needs_swap(stmt->endian, stmt->width)))) {
        snprintf(err, err_size, "64-bit value is not supported by ppc32");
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
    fprintf(out, "    b ess_arena_overflow\n");
}

static int codegen_ppc_common(FILE *out, const Program *program, int is_64bit,
                              char *err, size_t err_size)
{
    size_t i;
    const char *name = is_64bit ? "ppc64" : "ppc32";

    is_64 = is_64bit;
    slot_bytes = is_64 ? 8 : 4;

    if (is_64) {
        ld_op = "ld"; st_op = "std";
        lr_op = "ld"; sr_op = "std";
        addi_op = "addi"; add_op = "add"; sub_op = "subf";
        mull_op = "mulld"; div_op = "divdu";
        shl_op = "sld"; shr_op = "srd";
        cmp_op = "cmpd"; cmpi_op = "cmpdi";
    } else {
        ld_op = "lwz"; st_op = "stw";
        lr_op = "lwz"; sr_op = "stw";
        addi_op = "addi"; add_op = "add"; sub_op = "subf";
        mull_op = "mullw"; div_op = "divwu";
        shl_op = "slw"; shr_op = "srw";
        cmp_op = "cmpw"; cmpi_op = "cmpwi";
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

int codegen_ppc32(FILE *out, const Program *program, char *err, size_t err_size)
{
    return codegen_ppc_common(out, program, 0, err, err_size);
}

int codegen_ppc64(FILE *out, const Program *program, char *err, size_t err_size)
{
    return codegen_ppc_common(out, program, 1, err, err_size);
}

void codegen_ppc_set_little_endian(int little_endian)
{
    target_little_endian = little_endian ? 1 : 0;
}
