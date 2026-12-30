#include "codegen_x86_16.h"

#include "common.h"
#include "platform.h"
#include "platform_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Real-mode value model: one 16-bit register per value, 16-bit slots at
 * [bp-2*(slot+1)], and a flat binary with no relocation records. String
 * pointers are 16-bit offsets from the load address selected with --org. */

static unsigned long label_counter;

static int endian_needs_swap(int endian, int width)
{
    return endian == ENDIAN_BIG && width > 8;
}

static size_t slot_offset(size_t slot)
{
    return 2 * (slot + 1);
}

static int check_expr(const Expr *expr, char *err, size_t err_size);
static void emit_expr(FILE *out, const Expr *expr, const char *reg);

/* E//-to-E// call sequence for user-defined functions: arguments are
 * evaluated left to right into an outgoing stack area (16-bit words) and the
 * return value arrives in ax. */
static void emit_user_call(FILE *out, const char *name, Expr *const *args,
                           size_t arg_count)
{
    size_t frame = arg_count * 2;
    size_t i;

    if (frame > 0) {
        fprintf(out, "    sub sp, %zu\n", frame);
    }
    for (i = 0; i < arg_count; ++i) {
        emit_expr(out, args[i], "ax");
        fprintf(out, "    mov bx, sp\n");
        fprintf(out, "    mov [bx + %zu], ax\n", i * 2);
    }
    fprintf(out, "    call %s\n", name);
    if (frame > 0) {
        fprintf(out, "    add sp, %zu\n", frame);
    }
}

static int check_layout(const Expr *expr, char *err, size_t err_size)
{
    size_t i;

    if (expr->layout == NULL) {
        return 1;
    }
    for (i = 0; i < expr->layout->field_count; ++i) {
        if (expr->layout->fields[i].width > 16) {
            snprintf(err, err_size, "bitstruct field wider than 16 bits is not supported by x86_16");
            return 0;
        }
    }
    return 1;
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
        snprintf(err, err_size, "str, vec<T> and .ptr/.len are not supported by x86_16");
        return 0;
    }
    if ((expr->elem_size > 2 &&
         (expr->kind == EXPR_INDEX || expr->kind == EXPR_ALLOC ||
          expr->kind == EXPR_BINARY || expr->kind == EXPR_BITPACK ||
          (expr->kind == EXPR_FIELD && !expr->field_is_meta &&
           expr->struct_def == NULL))) ||
        (expr->width > 16 && endian_needs_swap(expr->endian, expr->width))) {
        snprintf(err, err_size, "value wider than 16 bits is not supported by x86_16");
        return 0;
    }
    if (!check_layout(expr, err, err_size) ||
        !check_expr(expr->sub, err, err_size) ||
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
        (((stmt->kind == STMT_INDEX_SET ||
           (stmt->kind == STMT_ASSIGN && stmt->field != NULL))) &&
         stmt->elem_size > 2) ||
        (stmt->width > 16 && endian_needs_swap(stmt->endian, stmt->width))) {
        snprintf(err, err_size, "high-level or 32/64-bit construct is not supported by x86_16");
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

/* Byte swap of a 16-bit value is a single rotate; wider values would need a
 * register pair and are rejected before emission. */
static void emit_byte_swap(FILE *out, const char *reg)
{
    if (strcmp(reg, "ax") != 0) {
        fprintf(out, "    mov ax, %s\n", reg);
        fprintf(out, "    rol ax, 8\n");
        fprintf(out, "    mov %s, ax\n", reg);
    } else {
        fprintf(out, "    rol ax, 8\n");
    }
}

static void emit_expr(FILE *out, const Expr *expr, const char *reg);
static void emit_branch_false(FILE *out, const Expr *cond, const char *label);

static int expr_is_aggregate(const Expr *expr)
{
    return expr->array_count > 0 || expr->type == TYPE_STRUCT;
}

/* Aggregate address into bx, then copied to dest. Slots are 16-bit words. */
static void emit_aggregate_addr(FILE *out, const Expr *expr, const char *dest)
{
    if (expr->kind == EXPR_IDENT) {
        if (expr->reg_name != NULL) {
            fprintf(out, "    mov bx, %s\n", expr->reg_name);
        } else {
            fprintf(out, "    mov bx, bp\n");
            fprintf(out, "    sub bx, %zu\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
        }
    } else if (expr->kind == EXPR_INDEX) {
        if (expr->reg_name != NULL) {
            fprintf(out, "    mov bx, %s\n", expr->reg_name);
        } else if (expr->base_is_array) {
            fprintf(out, "    mov bx, bp\n");
            fprintf(out, "    sub bx, %zu\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
        } else {
            fprintf(out, "    mov bx, [bp-%zu]\n", slot_offset(expr->slot));
        }
        fprintf(out, "    push bx\n");
        emit_expr(out, expr->sub, "di");
        if (expr->stride > 1) {
            fprintf(out, "    mov ax, di\n");
            fprintf(out, "    mov dx, %zu\n", expr->stride);
            fprintf(out, "    imul dx\n");
            fprintf(out, "    mov di, ax\n");
        }
        fprintf(out, "    pop bx\n");
        fprintf(out, "    add bx, di\n");
    } else if (expr->kind == EXPR_FIELD) {
        if (expr->sub != NULL) {
            if (expr->reg_name != NULL) {
                fprintf(out, "    mov bx, %s\n", expr->reg_name);
            } else if (expr->base_is_array) {
                fprintf(out, "    mov bx, bp\n");
                fprintf(out, "    sub bx, %zu\n",
                        slot_offset(expr->slot + expr->block_slots - 1));
            } else {
                fprintf(out, "    mov bx, [bp-%zu]\n", slot_offset(expr->slot));
            }
            fprintf(out, "    push bx\n");
            emit_expr(out, expr->sub, "di");
            if (expr->stride > 1) {
                fprintf(out, "    mov ax, di\n");
                fprintf(out, "    mov dx, %zu\n", expr->stride);
                fprintf(out, "    imul dx\n");
                fprintf(out, "    mov di, ax\n");
            }
            fprintf(out, "    pop bx\n");
            fprintf(out, "    add bx, di\n");
        } else if (expr->base_is_ptr) {
            if (expr->reg_name != NULL) {
                fprintf(out, "    mov bx, %s\n", expr->reg_name);
            } else {
                fprintf(out, "    mov bx, [bp-%zu]\n", slot_offset(expr->slot));
            }
        } else {
            fprintf(out, "    mov bx, bp\n");
            fprintf(out, "    sub bx, %zu\n",
                    slot_offset(expr->slot + expr->block_slots - 1));
        }
        if (expr->field_offset > 0) {
            fprintf(out, "    add bx, %zu\n", expr->field_offset);
        }
    }
    if (strcmp(dest, "bx") != 0) {
        fprintf(out, "    mov %s, bx\n", dest);
    }
}

static void emit_load_addr(FILE *out, const char *reg, int bytes,
                           int endian, int width)
{
    if (bytes == 1) {
        fprintf(out, "    xor ax, ax\n");
        fprintf(out, "    mov al, [bx]\n");
    } else {
        fprintf(out, "    mov ax, [bx]\n");
    }
    if (endian_needs_swap(endian, width)) {
        fprintf(out, "    rol ax, 8\n");
    }
    if (strcmp(reg, "ax") != 0) {
        fprintf(out, "    mov %s, ax\n", reg);
    }
}

static void emit_store_ax(FILE *out, int bytes, int endian, int width)
{
    if (endian_needs_swap(endian, width)) {
        fprintf(out, "    rol ax, 8\n");
    }
    if (bytes == 1) {
        fprintf(out, "    mov [bx], al\n");
    } else {
        fprintf(out, "    mov [bx], ax\n");
    }
}

static void emit_load(FILE *out, const Expr *expr, const char *reg)
{
    if (expr->reg_name != NULL) {
        if (strcmp(reg, expr->reg_name) != 0) {
            fprintf(out, "    mov %s, %s\n", reg, expr->reg_name);
        }
    } else {
        fprintf(out, "    mov %s, [bp-%zu]\n", reg, slot_offset(expr->slot));
    }
    if (expr->type != TYPE_PTR && endian_needs_swap(expr->endian, expr->width)) {
        emit_byte_swap(out, reg);
    }
}

static void emit_expr(FILE *out, const Expr *expr, const char *reg)
{
    switch (expr->kind) {
    case EXPR_INT:
        fprintf(out, "    mov %s, %u\n", reg, (unsigned int)expr->int_value);
        break;

    case EXPR_STRING:
        fprintf(out, "    mov %s, str_%zu\n", reg, expr->string_index);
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
        emit_aggregate_addr(out, expr, "bx");
        if (expr->type == TYPE_STRUCT) {
            if (strcmp(reg, "bx") != 0) {
                fprintf(out, "    mov %s, bx\n", reg);
            }
        } else {
            emit_load_addr(out, reg, expr->elem_size, expr->endian,
                           expr->elem_size * 8);
        }
        break;

    case EXPR_ALLOC:
        emit_expr(out, expr->sub, "dx");       /* requested size */
        fprintf(out, "    test dx, dx\n");
        fprintf(out, "    js ess_arena_overflow\n");
        fprintf(out, "    mov cx, [bp-%zu]\n", slot_offset(expr->used_slot));
        fprintf(out, "    mov ax, %u\n", (unsigned int)expr->capacity);
        fprintf(out, "    sub ax, cx\n");
        fprintf(out, "    jc ess_arena_overflow\n");
        fprintf(out, "    cmp dx, ax\n");
        fprintf(out, "    ja ess_arena_overflow\n");
        fprintf(out, "    mov ax, [bp-%zu]\n", slot_offset(expr->base_slot));
        fprintf(out, "    add ax, cx\n");
        fprintf(out, "    add cx, dx\n");
        fprintf(out, "    mov [bp-%zu], cx\n", slot_offset(expr->used_slot));
        if (strcmp(reg, "ax") != 0) {
            fprintf(out, "    mov %s, ax\n", reg);
        }
        break;

    case EXPR_BINARY: {
        unsigned long id = ++label_counter;
        char skip[32];

        snprintf(skip, sizeof(skip), ".setcc_%lu", id);
        emit_expr(out, expr->sub, "ax");
        fprintf(out, "    push ax\n");
        emit_expr(out, expr->right, "ax");
        fprintf(out, "    mov bx, ax\n");
        fprintf(out, "    pop ax\n");
        if (expr->op == BINOP_ADD) {
            fprintf(out, "    add ax, bx\n");
        } else if (expr->op == BINOP_SUB) {
            fprintf(out, "    sub ax, bx\n");
        } else if (expr->op == BINOP_MUL) {
            fprintf(out, "    mul bx\n");
        } else if (expr->op == BINOP_DIV) {
            fprintf(out, "    xor dx, dx\n");
            fprintf(out, "    div bx\n");
        } else if (expr->op == BINOP_MOD) {
            fprintf(out, "    xor dx, dx\n");
            fprintf(out, "    div bx\n");
            fprintf(out, "    mov ax, dx\n");
        } else if (expr->op == BINOP_SHL || expr->op == BINOP_SHR) {
            fprintf(out, "    mov cx, bx\n");
            fprintf(out, "    %s ax, cl\n",
                    expr->op == BINOP_SHL ? "shl" : "shr");
        } else if (expr->op == BINOP_AND) {
            fprintf(out, "    and ax, bx\n");
        } else if (expr->op == BINOP_OR) {
            fprintf(out, "    or ax, bx\n");
        } else if (expr->op == BINOP_XOR) {
            fprintf(out, "    xor ax, bx\n");
        } else {
            const char *jump = "jmp";
            switch (expr->op) {
            case BINOP_EQ: jump = "je"; break;
            case BINOP_NE: jump = "jne"; break;
            case BINOP_LT: jump = "jb"; break;
            case BINOP_LE: jump = "jbe"; break;
            case BINOP_GT: jump = "ja"; break;
            case BINOP_GE: jump = "jae"; break;
            default: break;
            }
            fprintf(out, "    cmp ax, bx\n");
            fprintf(out, "    mov ax, 0\n");
            fprintf(out, "    %s %s\n", jump, skip);
            fprintf(out, "    mov ax, 1\n");
            fprintf(out, "%s:\n", skip);
        }
        if (strcmp(reg, "ax") != 0) {
            fprintf(out, "    mov %s, ax\n", reg);
        }
        break;
    }

    case EXPR_UNARY: {
        unsigned long id = ++label_counter;
        emit_expr(out, expr->sub, "ax");
        if (expr->op == UNOP_NEG) {
            fprintf(out, "    neg ax\n");
        } else if (expr->op == UNOP_NOT) {
            fprintf(out, "    test ax, ax\n");
            fprintf(out, "    mov ax, 0\n");
            fprintf(out, "    jne .Lnot_end_%lu\n", id);
            fprintf(out, "    mov ax, 1\n");
            fprintf(out, ".Lnot_end_%lu:\n", id);
        } else {
            fprintf(out, "    not ax\n");
        }
        if (strcmp(reg, "ax") != 0) {
            fprintf(out, "    mov %s, ax\n", reg);
        }
        break;
    }

    case EXPR_CALL:
        emit_user_call(out, expr->name, expr->args, expr->arg_count);
        if (strcmp(reg, "ax") != 0) {
            fprintf(out, "    mov %s, ax\n", reg);
        }
        break;

    case EXPR_STRUCT_LIT:
    case EXPR_ARRAY_LIT:
        /* Aggregate literals are flattened into STMT_LET initializers. */
        break;

    case EXPR_SIZEOF:
        fprintf(out, "    mov ax, %u\n", (unsigned int)expr->type_size);
        if (strcmp(reg, "ax") != 0) {
            fprintf(out, "    mov %s, ax\n", reg);
        }
        break;

    case EXPR_BITPACK: {
        const BitStruct *layout = expr->layout;
        size_t value_index = 0;
        size_t cursor = 0;
        size_t i;
        int big = expr->endian == ENDIAN_BIG;

        fprintf(out, "    mov ax, 0\n");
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
            fprintf(out, "    push ax\n");
            emit_expr(out, expr->items[value_index], "bx");
            fprintf(out, "    mov cx, %u\n",
                    (unsigned int)((1u << field->width) - 1u));
            fprintf(out, "    and bx, cx\n");
            if (shift > 0) {
                fprintf(out, "    shl bx, %zu\n", shift);
            }
            fprintf(out, "    pop ax\n");
            fprintf(out, "    or ax, bx\n");
            cursor += (size_t)field->width;
            ++value_index;
        }
        if (strcmp(reg, "ax") != 0) {
            fprintf(out, "    mov %s, ax\n", reg);
        }
        break;
    }

    case EXPR_FIELD:
        if (expr->field_is_meta) {
            fprintf(out, "    mov ax, [bp-%zu]\n", slot_offset(expr->slot));
            fprintf(out, "    mov ax, [ax]\n");
            if (strcmp(reg, "ax") != 0) {
                fprintf(out, "    mov %s, ax\n", reg);
            }
            break;
        }
        emit_aggregate_addr(out, expr, "bx");
        if (expr->type == TYPE_STRUCT || expr->array_count > 0) {
            if (strcmp(reg, "bx") != 0) {
                fprintf(out, "    mov %s, bx\n", reg);
            }
        } else {
            emit_load_addr(out, reg, (int)expr->elem_size, expr->endian,
                           expr->width);
        }
        break;

    case EXPR_BUILTIN: {
        static const char *const regs[] = { "cx", "si", "di" };
        const char *helper = NULL;
        size_t i;

        if (strcmp(expr->name, "argc") == 0 ||
            strcmp(expr->name, "argv") == 0 ||
            strcmp(expr->name, "rdtsc") == 0) {
            fprintf(out, "    mov ax, 0\n");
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

        for (i = 0; i < expr->arg_count && i < 3; ++i) {
            emit_expr(out, expr->args[i], regs[i]);
        }
        if (helper != NULL) {
            fprintf(out, "    call %s\n", helper);
        } else {
            fprintf(out, "    mov ax, -1\n");
        }
        if (strcmp(reg, "ax") != 0) {
            fprintf(out, "    mov %s, ax\n", reg);
        }
        break;
    }
    }
}

static void emit_epilogue(FILE *out)
{
    fprintf(out, "    mov sp, bp\n");
    fprintf(out, "    pop bp\n");
    fprintf(out, "    ret\n");
}

static void emit_branch_false(FILE *out, const Expr *cond, const char *label)
{
    if (cond->kind == EXPR_BINARY &&
        (cond->op == BINOP_EQ || cond->op == BINOP_NE ||
         cond->op == BINOP_LT || cond->op == BINOP_LE ||
         cond->op == BINOP_GT || cond->op == BINOP_GE)) {
        const char *jump = NULL;
        switch (cond->op) {
        case BINOP_EQ: jump = "jne"; break;
        case BINOP_NE: jump = "je"; break;
        case BINOP_LT: jump = "jae"; break;
        case BINOP_LE: jump = "ja"; break;
        case BINOP_GT: jump = "jbe"; break;
        case BINOP_GE: jump = "jb"; break;
        default: break;
        }
        emit_expr(out, cond->sub, "ax");
        fprintf(out, "    push ax\n");
        emit_expr(out, cond->right, "ax");
        fprintf(out, "    mov bx, ax\n");
        fprintf(out, "    pop ax\n");
        fprintf(out, "    cmp ax, bx\n");
        fprintf(out, "    %s %s\n", jump != NULL ? jump : "jmp", label);
    } else {
        emit_expr(out, cond, "ax");
        fprintf(out, "    test ax, ax\n");
        fprintf(out, "    jz %s\n", label);
    }
}

static void emit_stmt(FILE *out, const Stmt *stmt)
{
    static const char *const arg_regs[] = { "cx", "si", "di" };
    size_t i;

    switch (stmt->kind) {
    case STMT_LET:
        if (!stmt->initialized &&
            (stmt->array_count > 0 || stmt->type == TYPE_STRUCT)) {
            size_t k;
            for (k = 0; k < stmt->block_slots; ++k) {
                fprintf(out, "    mov word [bp-%zu], 0\n",
                        slot_offset(stmt->slot + stmt->block_slots - k - 1));
            }
            for (k = 0; k < stmt->init_count; ++k) {
                fprintf(out, "    mov bx, bp\n");
                fprintf(out, "    sub bx, %zu\n",
                        slot_offset(stmt->slot + stmt->block_slots - 1));
                if (stmt->inits[k].offset > 0) {
                    fprintf(out, "    add bx, %zu\n", stmt->inits[k].offset);
                }
                fprintf(out, "    push bx\n");
                emit_expr(out, stmt->inits[k].value, "ax");
                fprintf(out, "    pop bx\n");
                emit_store_ax(out, stmt->inits[k].elem_size,
                              stmt->inits[k].endian, stmt->inits[k].width);
            }
            break;
        }
        /* fall through */
    case STMT_ASSIGN:
        if (stmt->kind == STMT_ASSIGN && stmt->field != NULL) {
            if (stmt->base_is_ptr) {
                if (stmt->reg_name != NULL) {
                    fprintf(out, "    mov bx, %s\n", stmt->reg_name);
                } else {
                    fprintf(out, "    mov bx, [bp-%zu]\n", slot_offset(stmt->slot));
                }
            } else {
                fprintf(out, "    mov bx, bp\n");
                fprintf(out, "    sub bx, %zu\n",
                        slot_offset(stmt->slot + stmt->block_slots - 1));
            }
            if (stmt->field_offset > 0) {
                fprintf(out, "    add bx, %zu\n", stmt->field_offset);
            }
            fprintf(out, "    push bx\n");
            emit_expr(out, &stmt->value, "ax");
            fprintf(out, "    pop bx\n");
            emit_store_ax(out, stmt->elem_size, stmt->endian, stmt->width);
            break;
        }
        emit_expr(out, &stmt->value, "ax");
        if (stmt->type != TYPE_PTR &&
            endian_needs_swap(stmt->endian, stmt->width)) {
            emit_byte_swap(out, "ax");
        }
        if (stmt->reg_name != NULL) {
            if (strcmp(stmt->reg_name, "ax") != 0) {
                fprintf(out, "    mov %s, ax\n", stmt->reg_name);
            }
        } else {
            fprintf(out, "    mov [bp-%zu], ax\n", slot_offset(stmt->slot));
        }
        break;

    case STMT_REG:
        emit_expr(out, &stmt->value, "ax");
        if (stmt->type != TYPE_PTR &&
            endian_needs_swap(stmt->endian, stmt->width)) {
            emit_byte_swap(out, "ax");
        }
        if (strcmp(stmt->reg_name, "ax") != 0) {
            fprintf(out, "    mov %s, ax\n", stmt->reg_name);
        }
        break;

    case STMT_VEC_PUSH:
        /* Rejected by validation: the 16-bit backend has no session runtime. */
        break;

    case STMT_INDEX_SET:
        if (stmt->base_is_array) {
            fprintf(out, "    mov bx, bp\n");
            fprintf(out, "    sub bx, %zu\n",
                    slot_offset(stmt->slot + stmt->block_slots - 1));
        } else if (stmt->reg_name != NULL) {
            fprintf(out, "    mov bx, %s\n", stmt->reg_name);
        } else {
            fprintf(out, "    mov bx, [bp-%zu]\n", slot_offset(stmt->slot));
        }
        fprintf(out, "    push bx\n");
        emit_expr(out, &stmt->index, "di");
        if (stmt->stride > 1) {
            fprintf(out, "    mov ax, di\n");
            fprintf(out, "    mov dx, %zu\n", stmt->stride);
            fprintf(out, "    imul dx\n");
            fprintf(out, "    mov di, ax\n");
        }
        fprintf(out, "    pop bx\n");
        fprintf(out, "    add bx, di\n");
        if (stmt->field != NULL && stmt->field_offset > 0) {
            fprintf(out, "    add bx, %zu\n", stmt->field_offset);
        }
        fprintf(out, "    push bx\n");
        emit_expr(out, &stmt->value, "ax");
        fprintf(out, "    pop bx\n");
        emit_store_ax(out, stmt->elem_size, stmt->endian, stmt->width);
        break;

    case STMT_RAW:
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
        emit_expr(out, &stmt->value, "ax");
        emit_epilogue(out);
        break;

    case STMT_BLOCK:
    case STMT_HIGH:
    case STMT_LOW:
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    sub sp, %zu\n", stmt->stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->stack_bytes > 0) {
            fprintf(out, "    add sp, %zu\n", stmt->stack_bytes);
        }
        break;

    case STMT_SESSION:
    case STMT_ARENA:
        fprintf(out, "    sub sp, %zu\n", stmt->stack_bytes);
        fprintf(out, "    mov cx, %lld\n", stmt->capacity);
        fprintf(out, "    call ess_arena_create\n");
        fprintf(out, "    mov [bp-%zu], ax\n", slot_offset(stmt->base_slot));
        fprintf(out, "    mov word [bp-%zu], 0\n", slot_offset(stmt->used_slot));
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        fprintf(out, "    mov ax, [bp-%zu]\n", slot_offset(stmt->base_slot));
        fprintf(out, "    call ess_arena_destroy\n");
        fprintf(out, "    mov word [bp-%zu], 0\n", slot_offset(stmt->base_slot));
        fprintf(out, "    mov word [bp-%zu], 0\n", slot_offset(stmt->used_slot));
        fprintf(out, "    add sp, %zu\n", stmt->stack_bytes);
        break;

    case STMT_IF: {
        unsigned long id = ++label_counter;
        char otherwise[32];
        char end[32];
        snprintf(otherwise, sizeof(otherwise), ".if_else_%lu", id);
        snprintf(end, sizeof(end), ".if_end_%lu", id);
        emit_branch_false(out, &stmt->cond, stmt->else_count > 0 ? otherwise : end);
        if (stmt->then_stack_bytes > 0) {
            fprintf(out, "    sub sp, %zu\n", stmt->then_stack_bytes);
        }
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        if (stmt->then_stack_bytes > 0) {
            fprintf(out, "    add sp, %zu\n", stmt->then_stack_bytes);
        }
        if (stmt->else_count > 0) {
            fprintf(out, "    jmp %s\n", end);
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
        snprintf(start, sizeof(start), ".while_%lu", id);
        snprintf(end, sizeof(end), ".while_end_%lu", id);
        fprintf(out, "%s:\n", start);
        emit_branch_false(out, &stmt->cond, end);
        for (i = 0; i < stmt->body_count; ++i) {
            emit_stmt(out, &stmt->body[i]);
        }
        fprintf(out, "    jmp %s\n", start);
        fprintf(out, "%s:\n", end);
        break;
    }

    case STMT_SWITCH: {
        unsigned long id = ++label_counter;
        char end[32];
        int default_index = -1;
        snprintf(end, sizeof(end), ".Lswitch_end_%lu", id);
        emit_expr(out, &stmt->cond, "ax");
        for (i = 0; i < stmt->case_count; ++i) {
            if (stmt->cases[i].is_default) {
                default_index = (int)i;
                continue;
            }
            fprintf(out, "    cmp ax, %u\n",
                    (unsigned int)(stmt->cases[i].value & 0xFFFF));
            fprintf(out, "    je .Lswitch_case_%lu_%zu\n", id, i);
        }
        if (default_index >= 0) {
            fprintf(out, "    jmp .Lswitch_default_%lu\n", id);
        } else {
            fprintf(out, "    jmp %s\n", end);
        }
        for (i = 0; i < stmt->case_count; ++i) {
            if (stmt->cases[i].is_default) {
                fprintf(out, ".Lswitch_default_%lu:\n", id);
            } else {
                fprintf(out, ".Lswitch_case_%lu_%zu:\n", id, i);
            }
            if (stmt->cases[i].stack_bytes > 0) {
                fprintf(out, "    sub sp, %zu\n", stmt->cases[i].stack_bytes);
            }
            {
                size_t s;
                for (s = 0; s < stmt->cases[i].body_count; ++s) {
                    emit_stmt(out, &stmt->cases[i].body[s]);
                }
            }
            if (stmt->cases[i].stack_bytes > 0) {
                fprintf(out, "    add sp, %zu\n", stmt->cases[i].stack_bytes);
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
    fprintf(out, "    push bp\n");
    fprintf(out, "    mov bp, sp\n");
    if (function->stack_bytes > 0) {
        fprintf(out, "    sub sp, %zu\n", function->stack_bytes);
    }
    /* Materialize stack-passed parameters into their analyzer slots. */
    for (i = 0; i < function->param_count; ++i) {
        fprintf(out, "    mov ax, [bp+%zu]\n", 4 + i * 2);
        fprintf(out, "    mov [bp-%zu], ax\n", slot_offset(i));
    }
    for (i = 0; i < function->body_count; ++i) {
        emit_stmt(out, &function->body[i]);
    }
    fprintf(out, "    mov ax, 0\n");
    emit_epilogue(out);
}

static void emit_strings(FILE *out, const Program *program)
{
    size_t i;

    for (i = 0; i < program->string_count; ++i) {
        const StringLiteral *string = &program->strings[i];
        size_t j;

        fprintf(out, "str_%zu: db ", i);
        for (j = 0; j < string->length; ++j) {
            if (j > 0) {
                fprintf(out, ", ");
            }
            fprintf(out, "0x%02X", (unsigned char)string->bytes[j]);
        }
        fprintf(out, "%s0x00\n", string->length > 0 ? ", " : "");
    }
}

int codegen_x86_16(FILE *out, const Program *program, char *err, size_t err_size)
{
    unsigned origin;
    int boot;
    size_t i;

    for (i = 0; i < program->function_count; ++i) {
        size_t s;
        for (s = 0; s < program->functions[i].body_count; ++s) {
            if (!check_stmt(&program->functions[i].body[s], err, err_size)) {
                return 0;
            }
        }
    }

    platform_x86_16_config(&origin, &boot);
    label_counter = 0;
    fprintf(out, "; Generated by essc -- E// 16-bit real-mode backend\n");
    fprintf(out, "bits 16\n");
    fprintf(out, "org 0x%04X\n", origin);
    for (i = 0; i < program->function_count; ++i) {
        if (program->functions[i].is_extern) {
            fprintf(out, "extern %s\n", program->functions[i].name);
        }
    }
    fprintf(out, "    jmp _start\n");

    emit_strings(out, program);
    fprintf(out, "\n");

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
