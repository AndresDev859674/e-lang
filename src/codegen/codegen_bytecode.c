#include "codegen_bytecode.h"

#include <stdio.h>
#include <string.h>

/* Slot layout: 0..127 are analyzer locals, 128..167 hold register bindings,
 * 168..247 are expression temporaries. The VM has 256 slots in total. */
#define BC_REG_BASE   128
#define BC_TMP_BASE   168
#define BC_TMP_MAX    248
#define BC_MAX_REGS   40

static int is_add_or_sub(int op)
{
    return op == BINOP_ADD || op == BINOP_SUB;
}

typedef struct {
    Bytecode *bc;
    long long tmp_top;
    int reg_count;
    char *reg_names[BC_MAX_REGS];
    long long reg_slots[BC_MAX_REGS];
    int overflow;
} Ctx;

static long long tmp_alloc(Ctx *ctx)
{
    long long slot = BC_TMP_BASE + ctx->tmp_top++;
    if (slot >= BC_TMP_MAX) {
        ctx->overflow = 1;
        return BC_TMP_MAX - 1;
    }
    return slot;
}

static void tmp_free(Ctx *ctx, long long slot)
{
    if (slot >= BC_TMP_BASE && slot == BC_TMP_BASE + ctx->tmp_top - 1) {
        --ctx->tmp_top;
    }
}

static long long reg_slot(Ctx *ctx, const char *name)
{
    int i;
    for (i = 0; i < ctx->reg_count; ++i) {
        if (strcmp(ctx->reg_names[i], name) == 0) {
            return ctx->reg_slots[i];
        }
    }
    if (ctx->reg_count >= BC_MAX_REGS) {
        ctx->overflow = 1;
        return -1;
    }
    ctx->reg_names[ctx->reg_count] = (char *)name; /* AST-owned string */
    ctx->reg_slots[ctx->reg_count] = BC_REG_BASE + ctx->reg_count;
    return ctx->reg_slots[ctx->reg_count++];
}

static long long expr_base(Ctx *ctx, const Expr *expr)
{
    if (expr->reg_name != NULL) {
        return reg_slot(ctx, expr->reg_name);
    }
    return (long long)expr->slot;
}

static int emit_expr(Ctx *ctx, const Expr *expr, long long dst,
                     char *err, size_t err_size)
{
    Bytecode *bc = ctx->bc;

    switch (expr->kind) {
    case EXPR_INT:
        bytecode_emit(bc, OP_CONST, expr->int_value, dst, 0, 0);
        break;

    case EXPR_STRING:
        bytecode_emit(bc, OP_STR, (long long)expr->string_index, dst, 0, 0);
        break;

    case EXPR_IDENT:
    case EXPR_MOVE: {
        long long src = expr_base(ctx, expr);
        if (src < 0) {
            snprintf(err, err_size, "too many bytecode registers");
            return 0;
        }
        bytecode_emit(bc, OP_MOV, src, dst, 0, 0);
        break;
    }

    case EXPR_INDEX: {
        long long index = tmp_alloc(ctx);
        long long size = expr->endian == ENDIAN_BIG
            ? -(long long)expr->elem_size : (long long)expr->elem_size;
        if (!emit_expr(ctx, expr->sub, index, err, err_size)) return 0;
        bytecode_emit(bc, OP_INDEX_LOAD, expr_base(ctx, expr), index, size, dst);
        tmp_free(ctx, index);
        break;
    }

    case EXPR_ALLOC: {
        long long size = tmp_alloc(ctx);
        if (!emit_expr(ctx, expr->sub, size, err, err_size)) return 0;
        bytecode_emit(bc, OP_ALLOC, (long long)expr->base_slot,
                      (long long)expr->used_slot, size, dst);
        tmp_free(ctx, size);
        break;
    }

    case EXPR_BINARY: {
        long long left;
        long long right;
        if (expr->str_concat) {
            snprintf(err, err_size, "bytecode: session str concatenation not supported");
            return 0;
        }
        if (!is_add_or_sub(expr->op)) {
            snprintf(err, err_size, "bytecode: operator not supported");
            return 0;
        }
        left = tmp_alloc(ctx);
        right = tmp_alloc(ctx);
        if (!emit_expr(ctx, expr->sub, left, err, err_size) ||
            !emit_expr(ctx, expr->right, right, err, err_size)) return 0;
        bytecode_emit(bc, expr->op == BINOP_ADD ? OP_ADD : OP_SUB,
                      left, right, dst, 0);
        tmp_free(ctx, right);
        tmp_free(ctx, left);
        break;
    }

    case EXPR_FIELD:
        snprintf(err, err_size, "bytecode: session fields not supported");
        return 0;

    case EXPR_BITPACK: {
        const BitStruct *layout = expr->layout;
        long long value = tmp_alloc(ctx);
        size_t item = 0;
        size_t cursor = 0;
        size_t i;
        int big = expr->endian == ENDIAN_BIG;

        bytecode_emit(bc, OP_CONST, 0, dst, 0, 0);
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
            if (item >= expr->item_count) {
                break;
            }
            shift = big
                ? (size_t)layout->total_bits - cursor - (size_t)field->width
                : cursor;
            if (!emit_expr(ctx, expr->items[item], value, err, err_size)) return 0;
            if (field->width < 64) {
                unsigned long long mask = (1ULL << field->width) - 1ULL;
                bytecode_emit(bc, OP_AND_IMM, value, (long long)mask, value, 0);
            }
            if (shift > 0) {
                bytecode_emit(bc, OP_SHL_IMM, value, (long long)shift, value, 0);
            }
            bytecode_emit(bc, OP_OR, dst, value, dst, 0);
            cursor += (size_t)field->width;
            ++item;
        }
        tmp_free(ctx, value);
        break;
    }

    case EXPR_BUILTIN:
        snprintf(err, err_size, "bytecode: builtin '%s' not supported",
                 expr->name != NULL ? expr->name : "builtin");
        return 0;
    }

    if (ctx->overflow) {
        snprintf(err, err_size, "too many bytecode temporaries");
        return 0;
    }
    return 1;
}

static int emit_stmt(Ctx *ctx, const Stmt *stmt, char *err, size_t err_size)
{
    Bytecode *bc = ctx->bc;
    size_t i;

    switch (stmt->kind) {
    case STMT_LET:
        if (stmt->type == TYPE_STR || stmt->type == TYPE_VEC) {
            snprintf(err, err_size, "bytecode: session-backed %s not supported",
                     stmt->type == TYPE_STR ? "str" : "vec<T>");
            return 0;
        }
        return emit_expr(ctx, &stmt->value, (long long)stmt->slot, err, err_size);

    case STMT_REG: {
        long long slot = reg_slot(ctx, stmt->reg_name);
        if (slot < 0) {
            snprintf(err, err_size, "too many bytecode registers");
            return 0;
        }
        return emit_expr(ctx, &stmt->value, slot, err, err_size);
    }

    case STMT_ASSIGN: {
        long long slot = stmt->reg_name != NULL
            ? reg_slot(ctx, stmt->reg_name) : (long long)stmt->slot;
        if (stmt->type == TYPE_STR || stmt->type == TYPE_VEC) {
            snprintf(err, err_size, "bytecode: session-backed assignment not supported");
            return 0;
        }
        if (slot < 0) {
            snprintf(err, err_size, "too many bytecode registers");
            return 0;
        }
        return emit_expr(ctx, &stmt->value, slot, err, err_size);
    }

    case STMT_INDEX_SET: {
        long long index = tmp_alloc(ctx);
        long long value = tmp_alloc(ctx);
        int ok;
        ok = emit_expr(ctx, &stmt->index, index, err, err_size) &&
             emit_expr(ctx, &stmt->value, value, err, err_size);
        if (ok) {
            long long size = stmt->endian == ENDIAN_BIG
                ? -(long long)stmt->elem_size : (long long)stmt->elem_size;
            bytecode_emit(bc, OP_INDEX_STORE, (long long)stmt->slot, index,
                          size, value);
        }
        tmp_free(ctx, value);
        tmp_free(ctx, index);
        return ok;
    }

    case STMT_CALL:
        if (strcmp(stmt->name, "send_buffer") == 0) {
            bytecode_emit(bc, OP_NOP, 0, 0, 0, 0); /* ownership sink */
            return 1;
        }
        if (strcmp(stmt->name, "sys_write") != 0) {
            snprintf(err, err_size, "bytecode: call '%s' not supported", stmt->name);
            return 0;
        }
        {
            long long fd = tmp_alloc(ctx);
            long long ptr = tmp_alloc(ctx);
            long long len = tmp_alloc(ctx);
            int ok = emit_expr(ctx, &stmt->args[0], fd, err, err_size) &&
                     emit_expr(ctx, &stmt->args[1], ptr, err, err_size) &&
                     emit_expr(ctx, &stmt->args[2], len, err, err_size);
            if (ok) {
                bytecode_emit(bc, OP_WRITE, fd, ptr, len, 0);
            }
            tmp_free(ctx, len);
            tmp_free(ctx, ptr);
            tmp_free(ctx, fd);
            return ok;
        }

    case STMT_RET: {
        long long value = tmp_alloc(ctx);
        int ok = emit_expr(ctx, &stmt->value, value, err, err_size);
        if (ok) {
            bytecode_emit(bc, OP_RET, value, 0, 0, 0);
        }
        tmp_free(ctx, value);
        return ok;
    }

    case STMT_BLOCK:
        for (i = 0; i < stmt->body_count; ++i) {
            if (!emit_stmt(ctx, &stmt->body[i], err, err_size)) return 0;
        }
        return 1;

    case STMT_HIGH:
    case STMT_LOW:
        for (i = 0; i < stmt->body_count; ++i) {
            if (!emit_stmt(ctx, &stmt->body[i], err, err_size)) return 0;
        }
        return 1;

    case STMT_VEC_PUSH:
        snprintf(err, err_size, "bytecode: vec push not supported");
        return 0;

    case STMT_ARENA:
    case STMT_SESSION:
        bytecode_emit(bc, OP_ARENA_BEGIN, (long long)stmt->base_slot,
                      (long long)stmt->used_slot, stmt->capacity, 0);
        for (i = 0; i < stmt->body_count; ++i) {
            if (!emit_stmt(ctx, &stmt->body[i], err, err_size)) return 0;
        }
        /* Deterministic scope-exit cleanup, just like the native backend. */
        bytecode_emit(bc, OP_ARENA_END, (long long)stmt->base_slot,
                      (long long)stmt->used_slot, 0, 0);
        return 1;

    case STMT_RAW:
    case STMT_ASM:
        /* Native machine bytes cannot be interpreted; stay pragmatic. */
        bytecode_emit(bc, OP_NOP, 0, 0, 0, 0);
        return 1;

    case STMT_IF:
    case STMT_WHILE:
        snprintf(err, err_size, "bytecode: control flow not supported");
        return 0;
    }
    return 1;
}

int codegen_bytecode(Bytecode *out, const Program *program,
                     char *err, size_t err_size)
{
    Ctx ctx;
    const Function *main_fn = NULL;
    size_t i;

    memset(&ctx, 0, sizeof(ctx));
    ctx.bc = out;

    for (i = 0; i < program->string_count; ++i) {
        bytecode_add_string(out, program->strings[i].bytes,
                            program->strings[i].length);
    }
    for (i = 0; i < program->function_count; ++i) {
        if (strcmp(program->functions[i].name, "main") == 0) {
            main_fn = &program->functions[i];
            break;
        }
    }
    if (main_fn == NULL) {
        snprintf(err, err_size, "no 'main' function");
        return 0;
    }
    for (i = 0; i < main_fn->body_count; ++i) {
        if (!emit_stmt(&ctx, &main_fn->body[i], err, err_size)) {
            return 0;
        }
    }
    bytecode_emit(out, OP_HALT, 0, 0, 0, 0);
    return 1;
}
