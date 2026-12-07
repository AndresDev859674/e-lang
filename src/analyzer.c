#include "analyzer.h"

#include "common.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define MAX_SYMBOLS  128
#define MAX_SCOPES   32
#define MAX_ARENAS   64

typedef struct {
    const char *name;
    EssType type;
    size_t slot;
    long long arena_id;         /* -1: not allocated from an arena */
    const char *reg_name;       /* Phase 4: physical register binding */
    int width;                  /* Phase 4: fixed bit width (pointee for ptr) */
    int endian;                 /* resolved byte order (pointee for ptr) */
    int moved;                  /* Phase 3: ownership transferred away */
    int line;
} Symbol;

typedef struct {
    const char *name;
    int line;
} Expired;

typedef struct {
    size_t base_slot;
    size_t used_slot;
    long long capacity;
    int active;
} Arena;

typedef struct {
    const Program *program;
    Symbol symbols[MAX_SYMBOLS];
    size_t symbol_count;
    size_t scope_starts[MAX_SCOPES];
    size_t depth;

    size_t free_slots[MAX_SYMBOLS];
    size_t free_count;
    size_t next_slot;

    Arena arenas[MAX_ARENAS];
    size_t arena_stack[MAX_ARENAS];
    size_t arena_depth;
    size_t arena_count;

    Expired expired[MAX_SYMBOLS];
    size_t expired_count;
} Ctx;

static void set_error(char *err, size_t err_size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, err_size, fmt, ap);
    va_end(ap);
}

static int is_register(const char *name)
{
    static const char *regs[] = {
        "rax", "rbx", "rcx", "rdx", "rsi", "rdi",
        "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"
    };
    size_t i;
    if (name == NULL) {
        return 0;
    }
    for (i = 0; i < sizeof(regs) / sizeof(regs[0]); ++i) {
        if (strcmp(name, regs[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

static size_t enter_scope(Ctx *ctx)
{
    size_t start = ctx->symbol_count;
    if (ctx->depth < MAX_SCOPES) {
        ctx->scope_starts[ctx->depth] = start;
        ++ctx->depth;
    }
    return start;
}

static void leave_scope(Ctx *ctx, size_t start, int arena_scope)
{
    size_t i;
    for (i = start; i < ctx->symbol_count; ++i) {
        Symbol *symbol = &ctx->symbols[i];
        if (arena_scope && symbol->arena_id > 0 && !symbol->moved &&
            ctx->expired_count < MAX_SYMBOLS) {
            ctx->expired[ctx->expired_count].name = symbol->name;
            ctx->expired[ctx->expired_count].line = symbol->line;
            ++ctx->expired_count;
        }
        if (ctx->free_count < MAX_SYMBOLS) {
            ctx->free_slots[ctx->free_count++] = symbol->slot;
        }
    }
    ctx->symbol_count = start;
    if (ctx->depth > 0) {
        --ctx->depth;
    }
}

static size_t alloc_slot(Ctx *ctx)
{
    if (ctx->free_count > 0) {
        return ctx->free_slots[--ctx->free_count];
    }
    if (ctx->next_slot < MAX_SYMBOLS) {
        return ctx->next_slot++;
    }
    return 0;
}

static void free_slot(Ctx *ctx, size_t slot)
{
    if (ctx->free_count < MAX_SYMBOLS) {
        ctx->free_slots[ctx->free_count++] = slot;
    }
}

static Symbol *lookup(Ctx *ctx, const char *name)
{
    /* Search inner scopes first, then outer ones (shadowing works by order). */
    size_t i = ctx->symbol_count;
    while (i > 0) {
        --i;
        if (strcmp(ctx->symbols[i].name, name) == 0) {
            return &ctx->symbols[i];
        }
    }
    return NULL;
}

static int resolve(Ctx *ctx, const char *name, int line, Symbol **out,
                   char *err, size_t err_size)
{
    Symbol *symbol = lookup(ctx, name);
    size_t i;

    if (symbol != NULL) {
        if (symbol->moved) {
            set_error(err, err_size, "line %d: use of moved '%s'", line, name);
            return 0;
        }
        *out = symbol;
        return 1;
    }
    for (i = 0; i < ctx->expired_count; ++i) {
        if (strcmp(ctx->expired[i].name, name) == 0) {
            set_error(err, err_size, "line %d: arena pointer '%s' out of scope", line, name);
            return 0;
        }
    }
    set_error(err, err_size, "line %d: undeclared '%s'", line, name);
    return 0;
}

static int resolve_endian(const Ctx *ctx, int endian)
{
    return endian == ENDIAN_DEFAULT ? ctx->program->default_endian : endian;
}

static int width_bytes(int width)
{
    if (width <= 8) return 1;
    if (width <= 16) return 2;
    if (width <= 32) return 4;
    return 8;
}

static void declare(Ctx *ctx, const char *name, EssType type, size_t slot,
                    long long arena_id, const char *reg_name, int width,
                    int endian, int line)
{
    if (ctx->symbol_count >= MAX_SYMBOLS) {
        return;
    }
    ctx->symbols[ctx->symbol_count].name = name;
    ctx->symbols[ctx->symbol_count].type = type;
    ctx->symbols[ctx->symbol_count].slot = slot;
    ctx->symbols[ctx->symbol_count].arena_id = arena_id;
    ctx->symbols[ctx->symbol_count].reg_name = reg_name;
    ctx->symbols[ctx->symbol_count].width = width;
    ctx->symbols[ctx->symbol_count].endian = endian;
    ctx->symbols[ctx->symbol_count].moved = 0;
    ctx->symbols[ctx->symbol_count].line = line;
    ++ctx->symbol_count;
}

static int builtin_argc(const char *name)
{
    if (strcmp(name, "argc") == 0) return 0;
    if (strcmp(name, "argv") == 0) return 1;
    if (strcmp(name, "sys_open") == 0) return 2;
    if (strcmp(name, "sys_read") == 0) return 3;
    if (strcmp(name, "sys_close") == 0) return 1;
    if (strcmp(name, "sys_run") == 0) return 1;
    if (strcmp(name, "sys_socket") == 0) return 3;
    if (strcmp(name, "sys_bind") == 0) return 3;
    if (strcmp(name, "sys_listen") == 0) return 2;
    if (strcmp(name, "sys_accept") == 0) return 3;
    if (strcmp(name, "sys_setsockopt") == 0) return 5;
    if (strcmp(name, "rdtsc") == 0) return 0;
    return -1;
}

static long long expr_owner(const Expr *expr)
{
    if (expr->kind == EXPR_IDENT || expr->kind == EXPR_INDEX ||
        expr->kind == EXPR_ALLOC || expr->kind == EXPR_MOVE) {
        return expr->arena_id;
    }
    return -1;
}

static int check_expr(Ctx *ctx, Expr *expr, char *err, size_t err_size)
{
    Symbol *symbol;

    switch (expr->kind) {
    case EXPR_INT:
    case EXPR_STRING:
        return 1; /* raw addresses and widening are allowed */

    case EXPR_ALLOC: {
        Arena *arena;
        if (ctx->arena_depth == 0) {
            set_error(err, err_size, "line %d: alloc outside arena", expr->line);
            return 0;
        }
        arena = &ctx->arenas[ctx->arena_stack[ctx->arena_depth - 1]];
        expr->base_slot = arena->base_slot;
        expr->used_slot = arena->used_slot;
        expr->capacity = arena->capacity;
        expr->arena_id = (long long)ctx->arena_stack[ctx->arena_depth - 1] + 1;
        return check_expr(ctx, expr->sub, err, err_size);
    }

    case EXPR_BINARY:
        return check_expr(ctx, expr->sub, err, err_size) &&
               check_expr(ctx, expr->right, err, err_size);

    case EXPR_BITPACK: {
        const BitStruct *layout = ast_find_bitstruct(ctx->program, expr->name);
        size_t values = 0;
        size_t i;
        if (layout == NULL) {
            set_error(err, err_size, "line %d: unknown bitstruct '%s'",
                      expr->line, expr->name);
            return 0;
        }
        for (i = 0; i < layout->field_count; ++i) {
            if (!layout->fields[i].is_pad) {
                ++values;
            }
        }
        if (values != expr->item_count) {
            set_error(err, err_size, "line %d: bitpack needs %zu values",
                      expr->line, values);
            return 0;
        }
        if (layout->total_bits < 1 || layout->total_bits > 64) {
            set_error(err, err_size, "line %d: bitstruct wider than 64 bits",
                      expr->line);
            return 0;
        }
        expr->total_bits = layout->total_bits;
        expr->layout = layout;
        expr->endian = resolve_endian(ctx, layout->endian);
        for (i = 0; i < expr->item_count; ++i) {
            if (!check_expr(ctx, expr->items[i], err, err_size)) {
                return 0;
            }
        }
        return 1;
    }

    case EXPR_MOVE:
        if (!resolve(ctx, expr->name, expr->line, &symbol, err, err_size)) {
            return 0;
        }
        symbol->moved = 1;
        expr->slot = symbol->slot;
        expr->arena_id = symbol->arena_id;
        expr->type = symbol->type;
        expr->elem_size = symbol->type == TYPE_PTR ? width_bytes(symbol->width) : 1;
        expr->width = symbol->width;
        expr->endian = symbol->endian;
        expr->reg_name = symbol->reg_name;
        return 1;

    case EXPR_IDENT:
    case EXPR_INDEX:
        if (!resolve(ctx, expr->name, expr->line, &symbol, err, err_size)) {
            return 0;
        }
        expr->slot = symbol->slot;
        expr->arena_id = symbol->arena_id;
        expr->type = symbol->type;
        expr->elem_size = symbol->type == TYPE_PTR ? width_bytes(symbol->width) : 1;
        expr->width = symbol->width;
        expr->endian = symbol->endian;
        expr->reg_name = symbol->reg_name;
        if (symbol->arena_id > 0 &&
            !ctx->arenas[(size_t)symbol->arena_id - 1].active) {
            set_error(err, err_size, "line %d: arena pointer '%s' out of scope",
                      expr->line, expr->name);
            return 0;
        }
        if (expr->kind == EXPR_INDEX) {
            return check_expr(ctx, expr->sub, err, err_size);
        }
        return 1;

    case EXPR_BUILTIN: {
        int expected = builtin_argc(expr->name);
        size_t i;
        if (expected < 0 || expr->arg_count != (size_t)expected) {
            set_error(err, err_size, "line %d: bad call to '%s'",
                      expr->line, expr->name != NULL ? expr->name : "builtin");
            return 0;
        }
        for (i = 0; i < expr->arg_count; ++i) {
            if (!check_expr(ctx, expr->args[i], err, err_size)) {
                return 0;
            }
        }
        return 1;
    }
    }
    return 1;
}

static int analyze_block(Ctx *ctx, Stmt *body, size_t count,
                         size_t *out_stack_bytes, int arena_scope,
                         char *err, size_t err_size)
{
    size_t locals = 0;
    size_t start;
    size_t i;
    size_t a;

    for (i = 0; i < count; ++i) {
        if (body[i].kind == STMT_LET) {
            ++locals;
        } else if (body[i].kind == STMT_ARENA) {
            locals += 2; /* base pointer + used offset */
        }
    }
    *out_stack_bytes = ((locals + 1) / 2) * 16;

    start = enter_scope(ctx);
    for (i = 0; i < count; ++i) {
        Stmt *stmt = &body[i];
        switch (stmt->kind) {
        case STMT_LET:
            if (!check_expr(ctx, &stmt->value, err, err_size)) {
                return 0;
            }
            stmt->endian = resolve_endian(ctx, stmt->endian);
            stmt->slot = alloc_slot(ctx);
            declare(ctx, stmt->name, stmt->type, stmt->slot,
                    expr_owner(&stmt->value), NULL, stmt->width, stmt->endian,
                    stmt->line);
            break;

        case STMT_REG:
            if (!is_register(stmt->reg_name)) {
                set_error(err, err_size, "line %d: unknown register '%s'",
                          stmt->line, stmt->reg_name);
                return 0;
            }
            if (!check_expr(ctx, &stmt->value, err, err_size)) {
                return 0;
            }
            stmt->endian = resolve_endian(ctx, stmt->endian);
            declare(ctx, stmt->name, stmt->type, (size_t)-1,
                    expr_owner(&stmt->value), stmt->reg_name, stmt->width,
                    stmt->endian, stmt->line);
            break;

        case STMT_ASSIGN: {
            Symbol *lhs;
            if (!resolve(ctx, stmt->name, stmt->line, &lhs, err, err_size)) {
                return 0;
            }
            if (lhs->arena_id > 0 &&
                !ctx->arenas[(size_t)lhs->arena_id - 1].active) {
                set_error(err, err_size, "line %d: arena pointer '%s' out of scope",
                          stmt->line, stmt->name);
                return 0;
            }
            if (!check_expr(ctx, &stmt->value, err, err_size)) {
                return 0;
            }
            stmt->slot = lhs->slot;
            stmt->type = lhs->type;
            stmt->width = lhs->width;
            stmt->endian = lhs->endian;
            stmt->reg_name = lhs->reg_name != NULL
                ? ess_strndup(lhs->reg_name, strlen(lhs->reg_name)) : NULL;
            break;
        }

        case STMT_RAW:
            for (a = 0; a < stmt->byte_count; ++a) {
                if (stmt->bytes[a].int_value < 0 ||
                    stmt->bytes[a].int_value > 255) {
                    set_error(err, err_size, "line %d: byte out of range",
                              stmt->bytes[a].line);
                    return 0;
                }
            }
            break;

        case STMT_ASM:
            break;

        case STMT_CALL:
            if (strcmp(stmt->name, "sys_write") == 0) {
                if (stmt->arg_count != 3) {
                    set_error(err, err_size, "line %d: sys_write needs 3 arguments",
                              stmt->line);
                    return 0;
                }
            } else if (strcmp(stmt->name, "send_buffer") == 0) {
                if (stmt->arg_count != 1) {
                    set_error(err, err_size, "line %d: send_buffer needs 1 argument",
                              stmt->line);
                    return 0;
                }
            } else if (strcmp(stmt->name, "sys_open") == 0 ||
                       strcmp(stmt->name, "sys_read") == 0 ||
                       strcmp(stmt->name, "sys_close") == 0 ||
                       strcmp(stmt->name, "sys_run") == 0) {
                int expected = builtin_argc(stmt->name);
                if (stmt->arg_count != (size_t)expected) {
                    set_error(err, err_size, "line %d: %s needs %d argument(s)",
                              stmt->line, stmt->name, expected);
                    return 0;
                }
            } else {
                set_error(err, err_size, "line %d: unknown function '%s'",
                          stmt->line, stmt->name);
                return 0;
            }
            for (a = 0; a < stmt->arg_count; ++a) {
                if (!check_expr(ctx, &stmt->args[a], err, err_size)) {
                    return 0;
                }
            }
            break;

        case STMT_RET:
            if (!check_expr(ctx, &stmt->value, err, err_size)) {
                return 0;
            }
            break;

        case STMT_INDEX_SET: {
            Symbol *base;
            if (!resolve(ctx, stmt->name, stmt->line, &base, err, err_size)) {
                return 0;
            }
            if (base->arena_id > 0 &&
                !ctx->arenas[(size_t)base->arena_id - 1].active) {
                set_error(err, err_size, "line %d: arena pointer '%s' out of scope",
                          stmt->line, stmt->name);
                return 0;
            }
            stmt->slot = base->slot;
            stmt->elem_size = base->type == TYPE_PTR ? width_bytes(base->width) : 1;
            stmt->endian = base->type == TYPE_PTR
                ? base->endian : ENDIAN_DEFAULT;
            if (!check_expr(ctx, &stmt->index, err, err_size) ||
                !check_expr(ctx, &stmt->value, err, err_size)) {
                return 0;
            }
            /* An explicit @endian bitstruct defines the on-wire byte order of
             * its packed value, even when stored through an unannotated
             * pointer. */
            if (stmt->value.kind == EXPR_BITPACK && stmt->value.layout != NULL &&
                stmt->value.layout->endian != ENDIAN_DEFAULT) {
                stmt->endian = stmt->value.endian;
            }
            break;
        }

        case STMT_BLOCK:
            if (!analyze_block(ctx, stmt->body, stmt->body_count,
                               &stmt->stack_bytes, 0, err, err_size)) {
                return 0;
            }
            break;

        case STMT_ARENA: {
            size_t index;
            size_t body_bytes;
            if (ctx->arena_count >= MAX_ARENAS) {
                set_error(err, err_size, "line %d: too many arenas", stmt->line);
                return 0;
            }
            stmt->base_slot = alloc_slot(ctx);
            stmt->used_slot = alloc_slot(ctx);
            stmt->stack_bytes = 16;
            index = ctx->arena_count++;
            ctx->arenas[index].base_slot = stmt->base_slot;
            ctx->arenas[index].used_slot = stmt->used_slot;
            ctx->arenas[index].capacity = stmt->capacity;
            ctx->arenas[index].active = 1;
            ctx->arena_stack[ctx->arena_depth++] = index;
            if (!analyze_block(ctx, stmt->body, stmt->body_count,
                               &body_bytes, 1, err, err_size)) {
                return 0;
            }
            stmt->stack_bytes = 16 + body_bytes;
            ctx->arenas[index].active = 0;
            --ctx->arena_depth;
            free_slot(ctx, stmt->base_slot);
            free_slot(ctx, stmt->used_slot);
            break;
        }

        case STMT_IF:
            if (!check_expr(ctx, &stmt->cond, err, err_size) ||
                !analyze_block(ctx, stmt->body, stmt->body_count,
                               &stmt->then_stack_bytes, 0, err, err_size)) {
                return 0;
            }
            if (stmt->else_count > 0 &&
                !analyze_block(ctx, stmt->else_body, stmt->else_count,
                               &stmt->else_stack_bytes, 0, err, err_size)) {
                return 0;
            }
            break;

        case STMT_WHILE:
            if (!check_expr(ctx, &stmt->cond, err, err_size) ||
                !analyze_block(ctx, stmt->body, stmt->body_count,
                               &stmt->stack_bytes, 0, err, err_size)) {
                return 0;
            }
            break;
        }
    }
    leave_scope(ctx, start, arena_scope);
    return 1;
}

static int analyze_function(const Program *program, Function *function,
                            char *err, size_t err_size)
{
    Ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.program = program;
    return analyze_block(&ctx, function->body, function->body_count,
                         &function->stack_bytes, 0, err, err_size);
}

int analyzer_analyze(const Program *program, char *err, size_t err_size)
{
    const Function *main_fn = NULL;
    size_t i;

    for (i = 0; i < program->function_count; ++i) {
        const Function *fn = &program->functions[i];
        size_t j;
        for (j = 0; j < i; ++j) {
            if (strcmp(program->functions[j].name, fn->name) == 0) {
                set_error(err, err_size, "line %d: duplicate function '%s'",
                          fn->line, fn->name);
                return 0;
            }
        }
        if (strcmp(fn->name, "main") == 0) {
            main_fn = fn;
        }
    }
    if (main_fn == NULL) {
        set_error(err, err_size, "no 'main' function");
        return 0;
    }

    for (i = 0; i < program->function_count; ++i) {
        if (!analyze_function(program, &program->functions[i], err, err_size)) {
            return 0;
        }
    }
    return 1;
}
