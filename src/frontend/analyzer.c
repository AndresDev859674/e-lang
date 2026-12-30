#include "analyzer.h"

#include "common.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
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
    const StructDef *struct_def;/* struct value / pointee / array element */
    size_t array_count;         /* fixed array length, 0 for scalar */
    size_t type_size;           /* total byte size */
    size_t block_slots;         /* frame slots occupied */
    size_t elem_size;           /* element byte size for arrays/pointers */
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
    Program *program;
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
static size_t target_slot_size = 8;

void analyzer_set_slot_bytes(size_t bytes)
{
    if (bytes > 0) {
        target_slot_size = bytes;
    }
}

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

static size_t slots_for_size(size_t size)
{
    size_t n = (size + target_slot_size - 1) / target_slot_size;
    return n == 0 ? 1 : n;
}

static size_t align_up_size(size_t value, size_t alignment)
{
    if (alignment <= 1) {
        return value;
    }
    return (value + alignment - 1) & ~(alignment - 1);
}

static size_t scalar_value_size(EssType type, int width)
{
    if (type == TYPE_PTR || type == TYPE_STR || type == TYPE_VEC) {
        return 8;
    }
    return (size_t)width_bytes(width);
}

static size_t scalar_align(EssType type, int width)
{
    size_t size = scalar_value_size(type, width);
    if (size > 8) {
        size = 8;
    }
    return size > 0 ? size : 1;
}

/* Byte size of a type spelling accepted by sizeof(...). */
static int scalar_type_size(const char *name, size_t *out)
{
    if (strcmp(name, "str") == 0) {
        *out = 8;
        return 1;
    }
    if (name[0] == 'u' && isdigit((unsigned char)name[1])) {
        int width = atoi(name + 1);
        if (width >= 1 && width <= 64) {
            *out = (size_t)width_bytes(width);
            return 1;
        }
        return 0;
    }
    if ((strncmp(name, "be_", 3) == 0 || strncmp(name, "le_", 3) == 0) &&
        name[3] == 'u') {
        int width = atoi(name + 4);
        if (width >= 1 && width <= 64) {
            *out = (size_t)width_bytes(width);
            return 1;
        }
    }
    return 0;
}

static int layout_struct_def(Ctx *ctx, StructDef *def,
                             char *err, size_t err_size);

/* Resolves a parsed type into its object size, alignment, index element size,
 * and named struct (element/pointee when one applies). */
static int resolve_layout(Ctx *ctx, EssType type, const char *struct_name,
                          size_t array_count, int width,
                          const StructDef **out_struct, size_t *out_index_size,
                          size_t *out_size, size_t *out_align,
                          char *err, size_t err_size, int line)
{
    const StructDef *sd = NULL;
    size_t value_size;
    size_t align;
    size_t index_size;

    if (type == TYPE_STRUCT) {
        StructDef *def = struct_name != NULL
            ? ast_find_struct(ctx->program, struct_name) : NULL;
        if (def == NULL) {
            set_error(err, err_size, "line %d: unknown struct '%s'", line,
                      struct_name != NULL ? struct_name : "?");
            return 0;
        }
        if (!layout_struct_def(ctx, def, err, err_size)) {
            return 0;
        }
        sd = def;
        value_size = def->size;
        align = def->align;
        index_size = def->size;
    } else if (type == TYPE_PTR) {
        value_size = 8;
        align = 8;
        if (struct_name != NULL) {
            StructDef *def = ast_find_struct(ctx->program, struct_name);
            if (def == NULL) {
                set_error(err, err_size, "line %d: unknown struct '%s'", line,
                          struct_name);
                return 0;
            }
            if (!layout_struct_def(ctx, def, err, err_size)) {
                return 0;
            }
            sd = def;
            index_size = def->size;
        } else {
            index_size = (size_t)width_bytes(width);
        }
    } else if (type == TYPE_STR || type == TYPE_VEC) {
        value_size = 8;
        align = 8;
        index_size = 8;
    } else {
        value_size = scalar_value_size(type, width);
        align = scalar_align(type, width);
        index_size = value_size;
    }

    if (array_count > 0) {
        if (value_size != 0 && array_count > (size_t)-1 / value_size) {
            set_error(err, err_size, "line %d: array is too large", line);
            return 0;
        }
        *out_size = value_size * array_count;
        *out_index_size = value_size;
    } else {
        *out_size = value_size;
        *out_index_size = index_size;
    }
    *out_struct = sd;
    *out_align = align;
    return 1;
}

static int layout_struct_def(Ctx *ctx, StructDef *def,
                             char *err, size_t err_size)
{
    size_t offset = 0;
    size_t max_align = 1;
    size_t i;

    if (def->state == 2) {
        return 1;
    }
    if (def->state == 1) {
        set_error(err, err_size, "recursive struct '%s' needs a pointer",
                  def->name);
        return 0;
    }
    def->state = 1;
    for (i = 0; i < def->field_count; ++i) {
        StructField *field = &def->fields[i];
        const StructDef *field_struct = NULL;
        size_t field_size;
        size_t field_align;

        if (field->type == TYPE_PTR && field->struct_name != NULL) {
            StructDef *target = ast_find_struct(ctx->program, field->struct_name);
            if (target == NULL) {
                set_error(err, err_size, "unknown struct '%s'", field->struct_name);
                return 0;
            }
            field_struct = target;
            field_size = 8;
            field_align = 8;
            field->elem_size = 8; /* array of pointers: elements are pointers */
        } else {
            size_t index_size = 0;
            if (!resolve_layout(ctx, field->type, field->struct_name,
                                field->array_count, field->width,
                                &field_struct, &index_size, &field_size,
                                &field_align, err, err_size, 0)) {
                return 0;
            }
            field->elem_size = index_size;
        }
        field->struct_def = field_struct;
        field->align = field_align;
        field->offset = align_up_size(offset, field_align);
        field->size = field_size;
        offset = field->offset + field_size;
        if (field_align > max_align) {
            max_align = field_align;
        }
    }
    def->align = max_align;
    def->size = align_up_size(offset, max_align);
    if (def->size == 0) {
        def->size = max_align;
    }
    def->state = 2;
    return 1;
}

static size_t alloc_slots(Ctx *ctx, size_t count)
{
    size_t base;
    if (count <= 1) {
        return alloc_slot(ctx);
    }
    if (ctx->next_slot + count > MAX_SYMBOLS) {
        ctx->limit_error = 1;
        ctx->limit_message = "too many live stack slots";
        return 0;
    }
    base = ctx->next_slot;
    ctx->next_slot += count;
    return base;
}

static StructField *find_struct_field(const StructDef *def, const char *name)
{
    size_t i;
    if (def == NULL) {
        return NULL;
    }
    for (i = 0; i < def->field_count; ++i) {
        if (strcmp(def->fields[i].name, name) == 0) {
            return &def->fields[i];
        }
    }
    return NULL;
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
    ctx->symbols[ctx->symbol_count].struct_def = NULL;
    ctx->symbols[ctx->symbol_count].array_count = 0;
    ctx->symbols[ctx->symbol_count].type_size = 8;
    ctx->symbols[ctx->symbol_count].block_slots = 1;
    ctx->symbols[ctx->symbol_count].elem_size = 1;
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
        expr->elem_size = (int)symbol->elem_size;
        expr->width = symbol->width;
        expr->endian = symbol->endian;
        expr->reg_name = symbol->reg_name;
        expr->struct_def = symbol->struct_def;
        expr->array_count = symbol->array_count;
        expr->type_size = symbol->type_size;
        expr->block_slots = symbol->block_slots;
        return 1;

    case EXPR_IDENT:
        if (!resolve(ctx, expr->name, expr->line, &symbol, err, err_size)) {
            return 0;
        }
        expr->slot = symbol->slot;
        expr->arena_id = symbol->arena_id;
        expr->type = symbol->type;
        expr->elem_size = (int)symbol->elem_size;
        expr->width = symbol->width;
        expr->endian = symbol->endian;
        expr->reg_name = symbol->reg_name;
        expr->struct_def = symbol->struct_def;
        expr->array_count = symbol->array_count;
        expr->type_size = symbol->type_size;
        expr->block_slots = symbol->block_slots;
        if (symbol->arena_id > 0 &&
            !ctx->arenas[(size_t)symbol->arena_id - 1].active) {
            set_error(err, err_size, "line %d: arena pointer '%s' out of scope",
                      expr->line, expr->name);
            return 0;
        }
        return 1;

    case EXPR_INDEX:
        if (!resolve(ctx, expr->name, expr->line, &symbol, err, err_size)) {
            return 0;
        }
        expr->slot = symbol->slot;
        expr->arena_id = symbol->arena_id;
        expr->reg_name = symbol->reg_name;
        expr->block_slots = symbol->block_slots;
        expr->base_is_array = symbol->array_count > 0;
        expr->stride = symbol->elem_size;
        expr->width = symbol->width;
        expr->endian = symbol->endian;
        if (symbol->arena_id > 0 &&
            !ctx->arenas[(size_t)symbol->arena_id - 1].active) {
            set_error(err, err_size, "line %d: arena pointer '%s' out of scope",
                      expr->line, expr->name);
            return 0;
        }
        if (symbol->type == TYPE_VEC) {
            if (!check_high(ctx, expr->line, "vec<T>", err, err_size)) {
                return 0;
            }
            expr->base_is_vec = 1;
            expr->elem_size = symbol->elem_width / 8;
            expr->stride = (size_t)expr->elem_size;
            expr->type = symbol->elem_type;
            expr->width = symbol->elem_width;
            expr->type_size = (size_t)expr->elem_size;
        } else {
            expr->elem_size = (int)symbol->elem_size;
            if (expr->elem_size <= 0) {
                expr->elem_size = 1;
            }
            expr->struct_def = symbol->struct_def;
            expr->type_size = symbol->elem_size;
            if (symbol->array_count > 0) {
                expr->type = symbol->type;
                expr->array_count = 0;
            } else {
                expr->type = symbol->struct_def != NULL
                    ? TYPE_STRUCT : symbol->type;
            }
        }
        return check_expr(ctx, expr->sub, err, err_size);

    case EXPR_FIELD: {
        const StructDef *base_struct = NULL;
        StructField *field;

        if (!resolve(ctx, expr->name, expr->line, &symbol, err, err_size)) {
            return 0;
        }
        expr->slot = symbol->slot;
        expr->reg_name = symbol->reg_name;
        expr->block_slots = symbol->block_slots;
        expr->base_is_ptr = symbol->type == TYPE_PTR;
        expr->base_is_array = symbol->array_count > 0;
        expr->elem_size = (int)symbol->elem_size;
        expr->stride = symbol->elem_size;
        if (symbol->arena_id > 0 &&
            !ctx->arenas[(size_t)symbol->arena_id - 1].active) {
            set_error(err, err_size, "line %d: arena pointer '%s' out of scope",
                      expr->line, expr->name);
            return 0;
        }
        if (expr->sub != NULL) {
            if (!check_expr(ctx, expr->sub, err, err_size)) {
                return 0;
            }
            base_struct = symbol->struct_def;
            if (base_struct == NULL) {
                set_error(err, err_size,
                          "line %d: '%s[...]' has no struct element",
                          expr->line, expr->name);
                return 0;
            }
        } else if (symbol->type == TYPE_STR) {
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
            expr->field_is_meta = 1;
            expr->type_size = 8;
            return 1;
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
            expr->field_is_meta = 1;
            expr->type_size = 8;
            return 1;
        } else {
            base_struct = symbol->struct_def;
        }
        if (base_struct == NULL) {
            set_error(err, err_size, "line %d: '%s' has no field '.%s'",
                      expr->line, expr->name, expr->field);
            return 0;
        }
        field = find_struct_field(base_struct, expr->field);
        if (field == NULL) {
            set_error(err, err_size, "line %d: struct '%s' has no field '%s'",
                      expr->line, base_struct->name, expr->field);
            return 0;
        }
        expr->field_offset = field->offset;
        expr->type = field->type;
        expr->width = field->width;
        expr->endian = resolve_endian(ctx, field->endian);
        expr->struct_def = field->struct_def;
        expr->array_count = field->array_count;
        expr->type_size = field->size;
        expr->elem_size = (int)field->elem_size;
        if (expr->elem_size == 0) {
            expr->elem_size = (int)field->size;
        }
        return 1;
    }

    case EXPR_SIZEOF: {
        if (expr->name != NULL) {
            StructDef *def = ast_find_struct(ctx->program, expr->name);
            if (def != NULL) {
                if (!layout_struct_def(ctx, def, err, err_size)) {
                    return 0;
                }
                expr->type_size = def->size;
            } else {
                size_t scalar = 0;
                Symbol *sym;
                if (scalar_type_size(expr->name, &scalar)) {
                    expr->type_size = scalar;
                } else if (resolve(ctx, expr->name, expr->line, &sym,
                                   err, err_size)) {
                    expr->type_size = sym->type_size > 0
                        ? sym->type_size : (size_t)width_bytes(sym->width);
                } else {
                    return 0;
                }
            }
        } else {
            if (!check_expr(ctx, expr->sub, err, err_size)) {
                return 0;
            }
            expr->type_size = expr->sub->type_size != 0
                ? expr->sub->type_size
                : (expr->sub->elem_size > 0
                   ? (size_t)expr->sub->elem_size : 8);
        }
        expr->type = TYPE_U64;
        expr->width = 64;
        expr->endian = ENDIAN_DEFAULT;
        expr->elem_size = 0;   /* a constant, not a memory access */
        return 1;
    }

    case EXPR_STRUCT_LIT:
    case EXPR_ARRAY_LIT:
        set_error(err, err_size,
                  "line %d: aggregate literal is only supported in a let initializer",
                  expr->line);
        return 0;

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
        expr->extern_call = callee->is_extern;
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

static int flatten_struct_init(Ctx *ctx, Expr *lit, const StructDef *def,
                               size_t base, Stmt *stmt,
                               char *err, size_t err_size);
static int flatten_array_init(Ctx *ctx, Expr *lit, EssType elem_type,
                              const StructDef *elem_sd, size_t elem_size,
                              size_t count, int width, int endian,
                              size_t base, Stmt *stmt,
                              char *err, size_t err_size);

static int add_init_store(Stmt *stmt, size_t offset, Expr *value,
                          int width, int endian, int elem_size)
{
    stmt->inits = (InitStore *)ess_realloc(
        stmt->inits, (stmt->init_count + 1) * sizeof(*stmt->inits));
    stmt->inits[stmt->init_count].offset = offset;
    stmt->inits[stmt->init_count].value = value;
    stmt->inits[stmt->init_count].width = width;
    stmt->inits[stmt->init_count].endian = endian;
    stmt->inits[stmt->init_count].elem_size = elem_size;
    ++stmt->init_count;
    return 1;
}

static int flatten_struct_init(Ctx *ctx, Expr *lit, const StructDef *def,
                               size_t base, Stmt *stmt,
                               char *err, size_t err_size)
{
    size_t i;
    size_t j;

    if (lit->kind != EXPR_STRUCT_LIT) {
        set_error(err, err_size,
                  "line %d: expected a '%s' struct literal",
                  lit->line, def->name);
        return 0;
    }
    if (lit->name != NULL && strcmp(lit->name, def->name) != 0) {
        set_error(err, err_size,
                  "line %d: literal is '%s', expected '%s'",
                  lit->line, lit->name, def->name);
        return 0;
    }
    lit->struct_def = def;
    lit->type = TYPE_STRUCT;
    lit->type_size = def->size;
    lit->elem_size = (int)def->size;
    for (i = 0; i < lit->item_count; ++i) {
        StructField *field = find_struct_field(def, lit->item_names[i]);
        size_t offset;
        if (field == NULL) {
            set_error(err, err_size,
                      "line %d: struct '%s' has no field '%s'",
                      lit->line, def->name, lit->item_names[i]);
            return 0;
        }
        for (j = 0; j < i; ++j) {
            if (strcmp(lit->item_names[j], lit->item_names[i]) == 0) {
                set_error(err, err_size,
                          "line %d: duplicate field '%s' in '%s' literal",
                          lit->line, lit->item_names[i], def->name);
                return 0;
            }
        }
        offset = base + field->offset;
        if (field->type == TYPE_STRUCT) {
            if (!flatten_struct_init(ctx, lit->items[i], field->struct_def,
                                     offset, stmt, err, err_size)) {
                return 0;
            }
        } else if (field->array_count > 0) {
            if (!flatten_array_init(ctx, lit->items[i], field->type,
                                    field->struct_def, field->elem_size,
                                    field->array_count, field->width,
                                    resolve_endian(ctx, field->endian),
                                    offset, stmt, err, err_size)) {
                return 0;
            }
        } else {
            if (!check_expr(ctx, lit->items[i], err, err_size)) {
                return 0;
            }
            if (!add_init_store(stmt, offset, lit->items[i], field->width,
                                resolve_endian(ctx, field->endian),
                                (int)field->size)) {
                return 0;
            }
        }
    }
    return 1;
}

static int flatten_array_init(Ctx *ctx, Expr *lit, EssType elem_type,
                              const StructDef *elem_sd, size_t elem_size,
                              size_t count, int width, int endian,
                              size_t base, Stmt *stmt,
                              char *err, size_t err_size)
{
    size_t i;

    if (lit->kind != EXPR_ARRAY_LIT) {
        set_error(err, err_size, "line %d: expected an array literal",
                  lit->line);
        return 0;
    }
    if (lit->item_count > count) {
        set_error(err, err_size,
                  "line %d: array literal has %zu elements, maximum is %zu",
                  lit->line, lit->item_count, count);
        return 0;
    }
    lit->array_count = count;
    lit->elem_size = (int)elem_size;
    lit->type_size = elem_size * count;
    for (i = 0; i < lit->item_count; ++i) {
        Expr *item = lit->items[i];
        size_t offset = base + i * elem_size;
        if (elem_sd != NULL) {
            if (!flatten_struct_init(ctx, item, elem_sd, offset, stmt,
                                     err, err_size)) {
                return 0;
            }
        } else {
            if (item->kind == EXPR_ARRAY_LIT ||
                item->kind == EXPR_STRUCT_LIT) {
                set_error(err, err_size,
                          "line %d: nested aggregate literal does not match the element type",
                          item->line);
                return 0;
            }
            if (!check_expr(ctx, item, err, err_size)) {
                return 0;
            }
            if (!add_init_store(stmt, offset, item, width, endian,
                                (int)elem_size)) {
                return 0;
            }
        }
    }
    (void)elem_type;
    return 1;
}

/* Rewrites an `assert(cond);` statement in place into its failing path:
 *   if (cond == 0) { sys_write(2, message, len); sys_exit(1); }
 * so every backend gets a working assert with no codegen support. The
 * condition expression is moved (not copied) into the guard so teardown
 * still owns every subexpression exactly once. */
static void lower_assert(Ctx *ctx, Stmt *stmt)
{
    Expr *cond;
    Stmt *fail;
    size_t msg_len = strlen(stmt->name);
    size_t msg_index;
    size_t a;

    cond = (Expr *)ess_malloc(sizeof(*cond));
    *cond = stmt->cond; /* transfer ownership */
    memset(&stmt->cond, 0, sizeof(stmt->cond));
    stmt->cond.kind = EXPR_BINARY;
    stmt->cond.line = stmt->line;
    stmt->cond.arena_id = -1;
    stmt->cond.op = BINOP_EQ;
    stmt->cond.sub = cond;
    stmt->cond.right = (Expr *)ess_malloc(sizeof(*stmt->cond.right));
    memset(stmt->cond.right, 0, sizeof(*stmt->cond.right));
    stmt->cond.right->kind = EXPR_INT;
    stmt->cond.right->line = stmt->line;
    stmt->cond.right->arena_id = -1;
    stmt->cond.right->int_value = 0;

    msg_index = ast_add_string(ctx->program, (const unsigned char *)stmt->name,
                               msg_len);

    fail = (Stmt *)ess_malloc(2 * sizeof(*fail));
    memset(fail, 0, 2 * sizeof(*fail));

    fail[0].kind = STMT_CALL;
    fail[0].line = stmt->line;
    fail[0].name = ess_strndup("sys_write", 9);
    fail[0].arg_count = 3;
    fail[0].args = (Expr *)ess_malloc(3 * sizeof(*fail[0].args));
    memset(fail[0].args, 0, 3 * sizeof(*fail[0].args));
    fail[0].args[0].kind = EXPR_INT;
    fail[0].args[0].int_value = 2; /* stderr */
    fail[0].args[1].kind = EXPR_STRING;
    fail[0].args[1].string_index = msg_index;
    fail[0].args[1].string_length = msg_len;
    fail[0].args[2].kind = EXPR_INT;
    fail[0].args[2].int_value = (long long)msg_len;

    fail[1].kind = STMT_CALL;
    fail[1].line = stmt->line;
    fail[1].name = ess_strndup("sys_exit", 8);
    fail[1].arg_count = 1;
    fail[1].args = (Expr *)ess_malloc(sizeof(*fail[1].args));
    memset(fail[1].args, 0, sizeof(*fail[1].args));
    fail[1].args[0].kind = EXPR_INT;
    fail[1].args[0].int_value = 1;

    for (a = 0; a < 3; ++a) {
        fail[0].args[a].line = stmt->line;
        fail[0].args[a].arena_id = -1;
    }
    fail[1].args[0].line = stmt->line;
    fail[1].args[0].arena_id = -1;

    stmt->kind = STMT_IF;
    stmt->body = fail;
    stmt->body_count = 2;
    stmt->else_body = NULL;
    stmt->else_count = 0;
    stmt->else_stack_bytes = 0;
    stmt->then_stack_bytes = 0;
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
        case STMT_LET: {
            const StructDef *sd = NULL;
            size_t index_size = 1;
            size_t type_size = 8;
            size_t align = 1;
            size_t block_slots;

            if (!resolve_layout(ctx, stmt->type, stmt->type_name,
                                stmt->array_count, stmt->width,
                                &sd, &index_size, &type_size, &align,
                                err, err_size, stmt->line)) {
                return 0;
            }
            stmt->struct_def = sd;
            stmt->type_size = type_size;
            stmt->elem_size = (int)index_size;
            block_slots = slots_for_size(type_size);
            stmt->block_slots = block_slots;

            stmt->endian = resolve_endian(ctx, stmt->endian);
            if (stmt->initialized) {
                if (stmt->array_count > 0) {
                    if (!flatten_array_init(ctx, &stmt->value, stmt->type,
                                            sd, index_size, stmt->array_count,
                                            stmt->width, stmt->endian, 0,
                                            stmt, err, err_size)) {
                        return 0;
                    }
                    stmt->initialized = 0; /* zero-fill then apply stores */
                } else if (stmt->type == TYPE_STRUCT) {
                    if (!flatten_struct_init(ctx, &stmt->value, sd, 0,
                                             stmt, err, err_size)) {
                        return 0;
                    }
                    stmt->initialized = 0; /* zero-fill then apply stores */
                } else if (stmt->type == TYPE_STR) {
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
            }
            stmt->slot = alloc_slots(ctx, block_slots);
            declare(ctx, stmt->name, stmt->type, stmt->slot,
                    stmt->initialized ? expr_owner(&stmt->value) : -1,
                    NULL, stmt->width, stmt->endian, stmt->line);
            if (ctx->symbol_count > 0) {
                Symbol *symbol = &ctx->symbols[ctx->symbol_count - 1];
                symbol->elem_width = stmt->elem_width;
                symbol->elem_type = stmt->elem_type;
                symbol->struct_def = sd;
                symbol->array_count = stmt->array_count;
                symbol->type_size = type_size;
                symbol->block_slots = block_slots;
                symbol->elem_size = index_size;
            }
            if (stmt->type == TYPE_VEC) {
                stmt->elem_size = stmt->elem_width / 8;
                if (stmt->value.kind == EXPR_BUILTIN &&
                    strcmp(stmt->value.name, "vec_new") == 0) {
                    stmt->value.elem_size = stmt->elem_width / 8;
                }
            }
            break;
        }

        case STMT_REG: {
            const StructDef *sd = NULL;
            size_t index_size = 1;
            size_t type_size = 8;
            size_t align = 1;

            if (!resolve_layout(ctx, stmt->type, stmt->type_name,
                                stmt->array_count, stmt->width,
                                &sd, &index_size, &type_size, &align,
                                err, err_size, stmt->line)) {
                return 0;
            }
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
            if (sd != NULL || stmt->array_count > 0 || type_size > 8) {
                set_error(err, err_size,
                          "line %d: a register binding must be a scalar", stmt->line);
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
        }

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
            stmt->slot = lhs->slot;
            stmt->reg_name = lhs->reg_name != NULL
                ? ess_strndup(lhs->reg_name, strlen(lhs->reg_name)) : NULL;
            stmt->block_slots = lhs->block_slots;
            stmt->base_is_ptr = lhs->type == TYPE_PTR;
            stmt->base_is_array = lhs->array_count > 0;

            if (stmt->field != NULL) {
                StructField *field;
                if (lhs->struct_def == NULL) {
                    set_error(err, err_size,
                              "line %d: '%s' has no struct field '%s'",
                              stmt->line, stmt->name, stmt->field);
                    return 0;
                }
                field = find_struct_field(lhs->struct_def, stmt->field);
                if (field == NULL) {
                    set_error(err, err_size,
                              "line %d: struct '%s' has no field '%s'",
                              stmt->line, lhs->struct_def->name, stmt->field);
                    return 0;
                }
                stmt->field_offset = field->offset;
                stmt->type = field->type;
                stmt->width = field->width;
                stmt->endian = resolve_endian(ctx, field->endian);
                stmt->struct_def = field->struct_def;
                stmt->type_size = field->size;
                stmt->array_count = field->array_count;
                stmt->elem_size = (int)field->elem_size;
                if (stmt->elem_size == 0) {
                    stmt->elem_size = (int)field->size;
                }
                if (!check_expr(ctx, &stmt->value, err, err_size)) {
                    return 0;
                }
                break;
            }

            if (lhs->array_count > 0 || lhs->struct_def != NULL) {
                set_error(err, err_size,
                          "line %d: assign a field or element, not a whole aggregate",
                          stmt->line);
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
            stmt->type = lhs->type;
            stmt->width = lhs->width;
            stmt->endian = lhs->endian;
            stmt->struct_def = lhs->struct_def;
            stmt->type_size = lhs->type_size;
            stmt->array_count = lhs->array_count;
            stmt->elem_size = (int)lhs->elem_size;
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
            } else if (strcmp(stmt->name, "sys_exit") == 0) {
                if (stmt->arg_count != 1) {
                    set_error(err, err_size, "line %d: sys_exit needs 1 argument",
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
                stmt->extern_call = callee->is_extern;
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
            stmt->block_slots = base->block_slots;
            stmt->base_is_array = base->array_count > 0;
            stmt->stride = base->elem_size;
            if (base->type == TYPE_VEC) {
                if (!check_high(ctx, stmt->line, "vec<T>", err, err_size)) {
                    return 0;
                }
                stmt->elem_size = base->elem_width / 8;
                stmt->stride = (size_t)stmt->elem_size;
                stmt->base_is_vec = 1;
                stmt->type = base->elem_type;
                stmt->width = base->elem_width;
                stmt->endian = ENDIAN_DEFAULT;
                stmt->type_size = (size_t)stmt->elem_size;
            } else {
                stmt->elem_size = (int)base->elem_size;
                if (stmt->elem_size <= 0) {
                    stmt->elem_size = 1;
                }
                stmt->endian = base->endian;
                stmt->struct_def = base->struct_def;
                stmt->type_size = base->elem_size;
                stmt->type = base->array_count > 0
                    ? base->type
                    : (base->struct_def != NULL ? TYPE_STRUCT : base->type);
                stmt->width = base->width;
            }
            if (!check_expr(ctx, &stmt->index, err, err_size)) {
                return 0;
            }
            if (stmt->field != NULL) {
                StructField *field;
                if (stmt->struct_def == NULL) {
                    set_error(err, err_size,
                              "line %d: '%s[...]' has no struct field '%s'",
                              stmt->line, stmt->name, stmt->field);
                    return 0;
                }
                field = find_struct_field(stmt->struct_def, stmt->field);
                if (field == NULL) {
                    set_error(err, err_size,
                              "line %d: struct '%s' has no field '%s'",
                              stmt->line, stmt->struct_def->name, stmt->field);
                    return 0;
                }
                stmt->field_offset = field->offset;
                stmt->type = field->type;
                stmt->width = field->width;
                stmt->endian = resolve_endian(ctx, field->endian);
                stmt->struct_def = field->struct_def;
                stmt->type_size = field->size;
                stmt->array_count = field->array_count;
                stmt->elem_size = (int)field->elem_size;
                if (stmt->elem_size == 0) {
                    stmt->elem_size = (int)field->size;
                }
            }
            if (!check_expr(ctx, &stmt->value, err, err_size)) {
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

        case STMT_ASSERT:
            if (!check_expr(ctx, &stmt->cond, err, err_size)) {
                return 0;
            }
            lower_assert(ctx, stmt);
            break;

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

        case STMT_SWITCH: {
            size_t c;
            size_t d;
            if (!check_expr(ctx, &stmt->cond, err, err_size)) {
                return 0;
            }
            for (c = 0; c < stmt->case_count; ++c) {
                for (d = 0; d < c; ++d) {
                    if (stmt->cases[c].is_default &&
                        stmt->cases[d].is_default) {
                        set_error(err, err_size,
                                  "line %d: duplicate 'default' case",
                                  stmt->cases[c].line);
                        return 0;
                    }
                    if (!stmt->cases[c].is_default &&
                        !stmt->cases[d].is_default &&
                        stmt->cases[c].value == stmt->cases[d].value) {
                        set_error(err, err_size,
                                  "line %d: duplicate case value %lld",
                                  stmt->cases[c].line, stmt->cases[c].value);
                        return 0;
                    }
                }
                if (!analyze_block(ctx, stmt->cases[c].body,
                                   stmt->cases[c].body_count,
                                   &stmt->cases[c].stack_bytes, 0,
                                   err, err_size)) {
                    return 0;
                }
            }
            break;
        }
        }
    }
    leave_scope(ctx, start, arena_scope);
    return !limit_reached(ctx, count > 0 ? body[count - 1].line : 0,
                          err, err_size);
}

static int analyze_function(Program *program, Function *function,
                            char *err, size_t err_size)
{
    Ctx ctx;
    size_t start;
    size_t i;

    if (function->is_extern) {
        return 1;   /* declaration only: no body or frame to analyze */
    }

    memset(&ctx, 0, sizeof(ctx));
    ctx.program = program;
    ctx.mode = function->mode;

    /* Parameters live in the function's outermost scope and occupy the first
     * stack slots, so ordinary identifier lookup finds them from the body. */
    start = enter_scope(&ctx);
    for (i = 0; i < function->param_count; ++i) {
        Param *param = &function->params[i];
        const StructDef *sd = NULL;
        size_t index_size = 1;
        size_t type_size = 8;
        size_t align = 1;
        int endian;
        size_t slot;

        if (!resolve_layout(&ctx, param->type, param->struct_name,
                            param->array_count, param->width,
                            &sd, &index_size, &type_size, &align,
                            err, err_size, function->line)) {
            leave_scope(&ctx, start, 0);
            return 0;
        }
        if (param->type == TYPE_STRUCT || param->array_count > 0) {
            set_error(err, err_size,
                      "line %d: aggregate parameters must be passed by pointer",
                      function->line);
            leave_scope(&ctx, start, 0);
            return 0;
        }
        endian = resolve_endian(&ctx, param->endian);
        slot = alloc_slots(&ctx, 1);
        declare(&ctx, param->name, param->type, slot, -1, NULL,
                param->width, endian, function->line);
        if (ctx.symbol_count > 0) {
            Symbol *symbol = &ctx.symbols[ctx.symbol_count - 1];
            symbol->struct_def = sd;
            symbol->type_size = type_size;
            symbol->block_slots = 1;
            symbol->elem_size = index_size;
        }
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

int analyzer_analyze(Program *program, char *err, size_t err_size)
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
        if (fn->return_type == TYPE_STRUCT || fn->return_array_count > 0) {
            set_error(err, err_size,
                      "line %d: returning a struct or array by value is not supported",
                      fn->line);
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
            if (fn->is_extern) {
                set_error(err, err_size, "line %d: 'main' cannot be extern", fn->line);
                return 0;
            }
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
