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
    const char *reg_name;       /* physical register binding */
    int width;                  /* fixed bit width (pointee for ptr) */
    int endian;                 /* resolved byte order (pointee for ptr) */
    int elem_width;             /* vec<T>: element bit width */
    int elem_type;              /* vec<T>: element type */
    int moved;                  /* ownership transferred away */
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
    int is_session;             /* session arena backing @high constructs */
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

    int mode;                   /* HybridMode: @low or @high */
    size_t session_depth;       /* active session arenas */
    int limit_error;            /* a fixed analysis table overflowed */
    const char *limit_message;
} Ctx;

static void set_error(char *err, size_t err_size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, err_size, fmt, ap);
    va_end(ap);
}

/* Turn a fixed-table overflow into a diagnostic instead of silently aliasing
 * slots or scopes, which would make the generated code read/write the wrong
 * stack frame location. */
static int limit_reached(Ctx *ctx, int line, char *err, size_t err_size)
{
    if (!ctx->limit_error) {
        return 0;
    }
    set_error(err, err_size, "line %d: %s", line, ctx->limit_message);
    return 1;
}

static const char *const default_regs[] = {
    "rax", "rbx", "rcx", "rdx", "rsi", "rdi",
    "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"
};

static const char *const *target_regs = default_regs;
static size_t target_reg_count = sizeof(default_regs) / sizeof(default_regs[0]);
static const char *target_name = "x86_64-linux";

void analyzer_set_target(const char *name, const char *const *registers,
                         size_t count)
{
    if (name != NULL && registers != NULL && count > 0) {
        target_name = name;
        target_regs = registers;
        target_reg_count = count;
    }
}

static int reg_name_equal(const char *a, const char *b)
{
    return a != NULL && b != NULL && strcmp(a, b) == 0;
}

/* `reg` bindings are validated against the physical register table installed
 * for the selected target. x86 targets use rax/r0-style names; MIPS targets
 * use $-less names such as v0, a0, t0, s0; PowerPC targets use r0/r1/r3..
 * Register tables for win32/win64, mips32/mips64, ppc32/ppc64 come from
 * target.c. */
static int is_register(const char *name)
{
    size_t i;
    if (name == NULL) {
        return 0;
    }
    for (i = 0; i < target_reg_count; ++i) {
        if (reg_name_equal(name, target_regs[i])) {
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
    } else {
        ctx->limit_error = 1;
        ctx->limit_message = "scope nesting is too deep";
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
        /* Register-bound symbols have no stack slot; (size_t)-1 would wrap to
         * offset 0 in slot_offset and alias the saved frame pointer. */
        if (symbol->slot != (size_t)-1 && ctx->free_count < MAX_SYMBOLS) {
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
    ctx->limit_error = 1;
    ctx->limit_message = "too many live stack slots";
    return 0;
}

static void free_slot(Ctx *ctx, size_t slot)
{
    if (ctx->free_count < MAX_SYMBOLS) {
        ctx->free_slots[ctx->free_count++] = slot;
    }
}

static Symbol *lookup(Ctx *ctx, const char *name){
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

static const Function *find_function(const Program *program, const char *name)
{
    size_t i;
    for (i = 0; i < program->function_count; ++i) {
        if (strcmp(program->functions[i].name, name) == 0) {
            return &program->functions[i];
        }
    }
    return NULL;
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
        ctx->limit_error = 1;
        ctx->limit_message = "too many live symbols";
        return;
    }
    ctx->symbols[ctx->symbol_count].name = name;
    ctx->symbols[ctx->symbol_count].type = type;
    ctx->symbols[ctx->symbol_count].slot = slot;
    ctx->symbols[ctx->symbol_count].arena_id = arena_id;
    ctx->symbols[ctx->symbol_count].reg_name = reg_name;
    ctx->symbols[ctx->symbol_count].width = width;
    ctx->symbols[ctx->symbol_count].endian = endian;
    ctx->symbols[ctx->symbol_count].elem_width = 0;
    ctx->symbols[ctx->symbol_count].elem_type = TYPE_INVALID;
    ctx->symbols[ctx->symbol_count].moved = 0;
    ctx->symbols[ctx->symbol_count].line = line;
    ++ctx->symbol_count;
}

static int check_high(Ctx *ctx, int line, const char *what,
                      char *err, size_t err_size)
{
    if (ctx->mode != MODE_HIGH) {
        set_error(err, err_size,
                  "line %d: high-level construct '%s' forbidden in @low mode",
                  line, what);
        return 0;
    }
    if (ctx->session_depth == 0) {
        set_error(err, err_size,
                  "line %d: '%s' requires an enclosing session", line, what);
        return 0;
    }
    return 1;
}

static Arena *innermost_session(Ctx *ctx)
{
    size_t i = ctx->arena_depth;
    while (i > 0) {
        size_t index = ctx->arena_stack[i - 1];
        --i;
        if (ctx->arenas[index].active && ctx->arenas[index].is_session) {
            return &ctx->arenas[index];
        }
    }
    return NULL;
}

static int check_high_expr(Ctx *ctx, int line, const char *what, Expr *expr,
                           char *err, size_t err_size)
{
    Arena *session;
    if (!check_high(ctx, line, what, err, err_size)) {
        return 0;
    }
    session = innermost_session(ctx);
    if (session == NULL) {
        set_error(err, err_size,
                  "line %d: '%s' requires an enclosing session", line, what);
        return 0;
    }
    expr->base_slot = session->base_slot;
    expr->used_slot = session->used_slot;
    expr->capacity = session->capacity;
    expr->arena_id = -1;        /* session storage, not an arena pointer */
    return 1;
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
    if (strcmp(name, "vec_new") == 0) return 0;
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

static int expr_is_string_literal(const Expr *expr)
{
    return expr->kind == EXPR_STRING;
}

static int expr_is_str(const Expr *expr)
{
    return expr->type == TYPE_STR ||
           (expr->kind == EXPR_BINARY && expr->str_concat);
}

static int expr_accepts_str(const Expr *expr)
{
    return expr_is_string_literal(expr) || expr_is_str(expr);
}

static int check_expr(Ctx *ctx, Expr *expr, char *err, size_t err_size);
static int check_str_expr(Ctx *ctx, Expr *expr, char *err, size_t err_size);
static void attach_string_conversion(Ctx *ctx, Expr *expr);

static int check_str_operand(const Expr *expr, char *err, size_t err_size)
{
    if (expr_accepts_str(expr)) {
        return 1;
    }
    set_error(err, err_size, "line %d: '+' needs str operands for concatenation",
              expr->line);
    return 0;
}

static int check_str_expr(Ctx *ctx, Expr *expr, char *err, size_t err_size)
{
    if (expr->kind == EXPR_STRING) {
        if (!check_high_expr(ctx, expr->line, "str", expr, err, err_size)) {
            return 0;
        }
        attach_string_conversion(ctx, expr);
        return 1;
    }

    if (expr->kind == EXPR_BINARY && expr->op == BINOP_ADD) {
        expr->str_concat = 1;
        if (!check_high_expr(ctx, expr->line, "str", expr, err, err_size)) {
            return 0;
        }
        if (!check_str_expr(ctx, expr->sub, err, err_size) ||
            !check_str_expr(ctx, expr->right, err, err_size)) {
            return 0;
        }
        return 1;
    }

    if (expr->kind == EXPR_IDENT || expr->kind == EXPR_MOVE) {
        if (!check_expr(ctx, expr, err, err_size)) {
            return 0;
        }
        if (expr->type == TYPE_STR) {
            return 1;
        }
    }

    set_error(err, err_size, "line %d: '+' needs str operands for concatenation",
              expr->line);
    return 0;
}

static void attach_string_conversion(Ctx *ctx, Expr *expr)
{
    Arena *session;
    if (expr->kind != EXPR_STRING) {
        return;
    }
    session = innermost_session(ctx);
    if (session == NULL) {
        return;
    }
    expr->base_slot = session->base_slot;
    expr->used_slot = session->used_slot;
    expr->capacity = session->capacity;
    expr->arena_id = -1;
}

static int check_expr(Ctx *ctx, Expr *expr, char *err, size_t err_size)
{
    Symbol *symbol;

    if (expr->kind == EXPR_BINARY && expr->op == BINOP_ADD &&
        expr->str_concat) {
        return check_str_expr(ctx, expr, err, err_size);
    }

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

    case EXPR_BINARY: {
        int left_str;
        int right_str;
        if (!check_expr(ctx, expr->sub, err, err_size) ||
            !check_expr(ctx, expr->right, err, err_size)) {
            return 0;
        }
        left_str = expr_is_str(expr->sub);
        right_str = expr_is_str(expr->right);
        if (expr->op == BINOP_ADD &&
            (expr->str_concat || left_str || right_str ||
             (expr_is_string_literal(expr->sub) &&
              (right_str || expr->str_concat)) ||
             (expr_is_string_literal(expr->right) &&
              (left_str || expr->str_concat)))) {
            expr->str_concat = 1;
            if (!check_high_expr(ctx, expr->line, "str", expr, err, err_size)) {
                return 0;
            }
            if (!check_str_operand(expr->sub, err, err_size) ||
                !check_str_operand(expr->right, err, err_size)) {
                return 0;
            }
            attach_string_conversion(ctx, expr->sub);
            attach_string_conversion(ctx, expr->right);
        }
        return 1;
    }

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
            if (symbol->type == TYPE_VEC) {
                if (!check_high(ctx, expr->line, "vec<T>", err, err_size)) {
                    return 0;
                }
                expr->base_is_vec = 1;
                expr->elem_size = symbol->elem_width / 8;
                expr->type = symbol->elem_type;
                expr->width = symbol->elem_width;
            }
            return check_expr(ctx, expr->sub, err, err_size);
        }
        return 1;

    case EXPR_FIELD: {
        /* base name, field name */
        if (!resolve(ctx, expr->name, expr->line, &symbol, err, err_size)) {
            return 0;
        }
        expr->slot = symbol->slot;
        expr->reg_name = symbol->reg_name;
        if (symbol->arena_id > 0 &&
            !ctx->arenas[(size_t)symbol->arena_id - 1].active) {
            set_error(err, err_size, "line %d: arena pointer '%s' out of scope",
                      expr->line, expr->name);
            return 0;
        }
        if (symbol->type == TYPE_STR) {
            if (!check_high(ctx, expr->line, "str", err, err_size)) {
                return 0;
            }
            if (strcmp(expr->field, "ptr") == 0) {
                expr->type = TYPE_PTR;
                expr->width = 8;
                expr->endian = ENDIAN_DEFAULT;
                expr->elem_size = 1;
            } else if (strcmp(expr->field, "len") == 0) {
                expr->type = TYPE_U64;
                expr->width = 64;
                expr->endian = ENDIAN_DEFAULT;
            } else {
                set_error(err, err_size, "line %d: unknown str field '.%s'",
                          expr->line, expr->field);
                return 0;
            }
        } else if (symbol->type == TYPE_VEC) {
            if (!check_high(ctx, expr->line, "vec<T>", err, err_size)) {
                return 0;
            }
            if (strcmp(expr->field, "len") == 0) {
                expr->type = TYPE_U64;
                expr->width = 64;
                expr->endian = ENDIAN_DEFAULT;
            } else {
                set_error(err, err_size, "line %d: unknown vec field '.%s'",
                          expr->line, expr->field);
                return 0;
            }
        } else {
            set_error(err, err_size, "line %d: '%s' has no field '.%s'",
                      expr->line, expr->name, expr->field);
            return 0;
        }
        return 1;
    }

    case EXPR_UNARY:
        if (!check_expr(ctx, expr->sub, err, err_size)) {
            return 0;
        }
        expr->type = expr->sub->type;
        expr->width = expr->op == UNOP_NOT ? 64 : expr->sub->width;
        expr->endian = expr->sub->endian;
        expr->elem_size = expr->sub->elem_size;
        return 1;

    case EXPR_CALL: {
        const Function *callee = find_function(ctx->program, expr->name);
        size_t i;
        if (callee == NULL) {
            set_error(err, err_size, "line %d: unknown function '%s'",
                      expr->line, expr->name);
            return 0;
        }
        if (callee->param_count != expr->arg_count) {
            set_error(err, err_size,
                      "line %d: function '%s' expects %zu argument(s), got %zu",
                      expr->line, expr->name, callee->param_count,
                      expr->arg_count);
            return 0;
        }
        for (i = 0; i < expr->arg_count; ++i) {
            if (!check_expr(ctx, expr->args[i], err, err_size)) {
                return 0;
            }
        }
        expr->type = callee->return_type;
        expr->width = callee->return_width;
        expr->endian = resolve_endian(ctx, callee->return_endian);
        expr->elem_size = width_bytes(callee->return_width);
        return 1;
    }

    case EXPR_BUILTIN: {
        int expected = builtin_argc(expr->name);
        size_t i;
        if (strcmp(expr->name, "vec_new") == 0) {
            if (expr->arg_count != 0) {
                set_error(err, err_size, "line %d: vec_new needs 0 arguments",
                          expr->line);
                return 0;
            }
            if (!check_high_expr(ctx, expr->line, "vec<T>", expr, err,
                                 err_size)) {
                return 0;
            }
            return 1;
        }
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
        } else if (body[i].kind == STMT_SESSION) {
            locals += 2; /* session base pointer + used offset */
        }
    }
    *out_stack_bytes = ((locals + 1) / 2) * 16;

    start = enter_scope(ctx);
    if (limit_reached(ctx, count > 0 ? body[0].line : 0, err, err_size)) {
        return 0;
    }
    for (i = 0; i < count; ++i) {
        Stmt *stmt = &body[i];
        if (limit_reached(ctx, stmt->line, err, err_size)) {
            return 0;
        }
        switch (stmt->kind) {
        case STMT_LET:
            if (stmt->type == TYPE_STR) {
                if (!check_high(ctx, stmt->line, "str", err, err_size)) {
                    return 0;
                }
                if (!check_str_expr(ctx, &stmt->value, err, err_size)) {
                    return 0;
                }
            } else if (stmt->type == TYPE_VEC) {
                if (!check_high(ctx, stmt->line, "vec<T>", err, err_size)) {
                    return 0;
                }
                if (!check_expr(ctx, &stmt->value, err, err_size)) {
                    return 0;
                }
            } else if (!check_expr(ctx, &stmt->value, err, err_size)) {
                return 0;
            }
            stmt->endian = resolve_endian(ctx, stmt->endian);
            stmt->slot = alloc_slot(ctx);
            declare(ctx, stmt->name, stmt->type, stmt->slot,
                    expr_owner(&stmt->value), NULL, stmt->width, stmt->endian,
                    stmt->line);
            if (ctx->symbol_count > 0) {
                Symbol *symbol = &ctx->symbols[ctx->symbol_count - 1];
                symbol->elem_width = stmt->elem_width;
                symbol->elem_type = stmt->elem_type;
            }
            if (stmt->type == TYPE_VEC) {
                stmt->elem_size = stmt->elem_width / 8;
                if (stmt->value.kind == EXPR_BUILTIN &&
                    strcmp(stmt->value.name, "vec_new") == 0) {
                    stmt->value.elem_size = stmt->elem_width / 8;
                }
            }
            break;

        case STMT_REG:
            if (stmt->type == TYPE_STR || stmt->type == TYPE_VEC) {
                if (ctx->mode != MODE_HIGH) {
                    set_error(err, err_size,
                              "line %d: high-level construct '%s' forbidden in @low mode",
                              stmt->line, stmt->type == TYPE_STR ? "str" : "vec<T>");
                } else {
                    set_error(err, err_size,
                              "line %d: high-level type cannot bind a CPU register",
                              stmt->line);
                }
                return 0;
            }
            if (!is_register(stmt->reg_name)) {
                set_error(err, err_size,
                          "line %d: register '%s' is not available on target '%s'",
                          stmt->line, stmt->reg_name, target_name);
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
            if (lhs->type == TYPE_STR) {
                if (!check_high(ctx, stmt->line, "str", err, err_size)) {
                    return 0;
                }
                if (!check_str_expr(ctx, &stmt->value, err, err_size)) {
                    return 0;
                }
            } else if (lhs->type == TYPE_VEC) {
                if (!check_high(ctx, stmt->line, "vec<T>", err, err_size)) {
                    return 0;
                }
                if (!check_expr(ctx, &stmt->value, err, err_size)) {
                    return 0;
                }
            } else if (!check_expr(ctx, &stmt->value, err, err_size)) {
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
                const Function *callee = find_function(ctx->program, stmt->name);
                if (callee == NULL) {
                    set_error(err, err_size, "line %d: unknown function '%s'",
                              stmt->line, stmt->name);
                    return 0;
                }
                if (callee->param_count != stmt->arg_count) {
                    set_error(err, err_size,
                              "line %d: function '%s' expects %zu argument(s), got %zu",
                              stmt->line, stmt->name, callee->param_count,
                              stmt->arg_count);
                    return 0;
                }
                stmt->user_call = 1;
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

        case STMT_VEC_PUSH: {
            Symbol *base;
            Arena *session;
            if (!check_high(ctx, stmt->line, "vec<T>", err, err_size)) {
                return 0;
            }
            if (!resolve(ctx, stmt->name, stmt->line, &base, err, err_size)) {
                return 0;
            }
            if (base->type != TYPE_VEC) {
                set_error(err, err_size, "line %d: '%s' is not vec<T>",
                          stmt->line, stmt->name);
                return 0;
            }
            if (!check_expr(ctx, &stmt->value, err, err_size)) {
                return 0;
            }
            session = innermost_session(ctx);
            if (session == NULL) {
                set_error(err, err_size,
                          "line %d: 'vec<T>' requires an enclosing session",
                          stmt->line);
                return 0;
            }
            stmt->slot = base->slot;
            stmt->elem_size = base->elem_width / 8;
            stmt->elem_width = base->elem_width;
            stmt->elem_type = base->elem_type;
            stmt->base_slot = session->base_slot;
            stmt->used_slot = session->used_slot;
            stmt->capacity = session->capacity;
            break;
        }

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
            stmt->reg_name = base->reg_name != NULL
                ? ess_strndup(base->reg_name, strlen(base->reg_name)) : NULL;
            stmt->elem_size = base->type == TYPE_PTR ? width_bytes(base->width) : 1;
            stmt->endian = base->type == TYPE_PTR
                ? base->endian : ENDIAN_DEFAULT;
            if (base->type == TYPE_VEC) {
                if (!check_high(ctx, stmt->line, "vec<T>", err, err_size)) {
                    return 0;
                }
                stmt->elem_size = base->elem_width / 8;
                stmt->base_is_vec = 1;
            }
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

        case STMT_HIGH:
        case STMT_LOW: {
            int saved_mode = ctx->mode;
            ctx->mode = stmt->kind == STMT_HIGH ? MODE_HIGH : MODE_LOW;
            if (!analyze_block(ctx, stmt->body, stmt->body_count,
                               &stmt->stack_bytes, 0, err, err_size)) {
                return 0;
            }
            ctx->mode = saved_mode;
            break;
        }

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
            if (limit_reached(ctx, stmt->line, err, err_size)) {
                return 0;
            }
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

        case STMT_SESSION: {
            size_t index;
            size_t body_bytes;
            if (ctx->arena_count >= MAX_ARENAS) {
                set_error(err, err_size, "line %d: too many sessions", stmt->line);
                return 0;
            }
            stmt->base_slot = alloc_slot(ctx);
            stmt->used_slot = alloc_slot(ctx);
            stmt->stack_bytes = 16;
            if (limit_reached(ctx, stmt->line, err, err_size)) {
                return 0;
            }
            index = ctx->arena_count++;
            ctx->arenas[index].base_slot = stmt->base_slot;
            ctx->arenas[index].used_slot = stmt->used_slot;
            ctx->arenas[index].capacity = stmt->capacity;
            ctx->arenas[index].active = 1;
            ctx->arenas[index].is_session = 1;
            ctx->arena_stack[ctx->arena_depth++] = index;
            ctx->session_depth++;
            if (!analyze_block(ctx, stmt->body, stmt->body_count,
                               &body_bytes, 1, err, err_size)) {
                return 0;
            }
            stmt->stack_bytes = 16 + body_bytes;
            ctx->session_depth--;
            ctx->arenas[index].active = 0;
            ctx->arenas[index].is_session = 0;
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
    return !limit_reached(ctx, count > 0 ? body[count - 1].line : 0,
                          err, err_size);
}

static int analyze_function(const Program *program, Function *function,
                            char *err, size_t err_size)
{
    Ctx ctx;
    size_t start;
    size_t i;

    memset(&ctx, 0, sizeof(ctx));
    ctx.program = program;
    ctx.mode = function->mode;

    /* Parameters live in the function's outermost scope and occupy the first
     * stack slots, so ordinary identifier lookup finds them from the body. */
    start = enter_scope(&ctx);
    for (i = 0; i < function->param_count; ++i) {
        Param *param = &function->params[i];
        int endian = resolve_endian(&ctx, param->endian);
        size_t slot = alloc_slot(&ctx);
        declare(&ctx, param->name, param->type, slot, -1, NULL,
                param->width, endian, function->line);
    }
    if (!analyze_block(&ctx, function->body, function->body_count,
                       &function->stack_bytes, 0, err, err_size)) {
        leave_scope(&ctx, start, 0);
        return 0;
    }
    leave_scope(&ctx, start, 0);

    /* The prologue frame covers every slot the function ever uses, including
     * parameter slots and slots of nested scopes. */
    function->stack_bytes = ((ctx.next_slot * 8 + 15) / 16) * 16;
    return 1;
}

int analyzer_analyze(const Program *program, char *err, size_t err_size)
{
    const Function *main_fn = NULL;
    size_t i;

    for (i = 0; i < program->function_count; ++i) {
        const Function *fn = &program->functions[i];
        size_t j;
        if (fn->mode != MODE_HIGH && fn->mode != MODE_LOW) {
            set_error(err, err_size, "line %d: invalid hybrid mode", fn->line);
            return 0;
        }
        if (fn->mode == MODE_LOW &&
            (fn->return_type == TYPE_STR || fn->return_type == TYPE_VEC)) {
            set_error(err, err_size,
                      "line %d: high-level construct '%s' forbidden in @low mode",
                      fn->line, fn->return_type == TYPE_STR ? "str" : "vec<T>");
            return 0;
        }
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
