#include "parser.h"

#include "common.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_INCLUDE_STACK 64
#define MAX_INCLUDED_FILES 256

typedef struct {
    char *active[MAX_INCLUDE_STACK];   /* canonical paths currently being read */
    size_t active_count;
    char *done[MAX_INCLUDED_FILES];    /* canonical paths already included */
    size_t done_count;
} IncludeState;

typedef struct {
    const Token *tokens;
    size_t count;
    size_t pos;
    const char *source_path;           /* file the tokens came from, or NULL */
    IncludeState *includes;
    Program *program;
    char error[256];

    /* Name of the test block currently being parsed, or NULL outside one.
     * Borrowed from the Function being built; used for assert diagnostics. */
    const char *current_test;

    /* Compile-time constants seen so far. Enum members are stored under
     * "Enum.Member"; the table lives for the whole compilation unit. */
    struct {
        char *name;
        long long value;
    } consts[512];
    size_t const_count;
} Parser;

static const Token *peek(const Parser *p)
{
    return &p->tokens[p->pos];
}

static void set_error(Parser *p, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->error, sizeof(p->error), fmt, ap);
    va_end(ap);
}

static int const_lookup(Parser *p, const char *name, long long *out)
{
    size_t i = p->const_count;
    while (i > 0) {
        --i;
        if (strcmp(p->consts[i].name, name) == 0) {
            *out = p->consts[i].value;
            return 1;
        }
    }
    return 0;
}

static int const_add(Parser *p, const char *name, long long value)
{
    size_t i;
    for (i = p->const_count; i > 0; --i) {
        if (strcmp(p->consts[i - 1].name, name) == 0) {
            p->consts[i - 1].value = value;
            return 1;
        }
    }
    if (p->const_count >= sizeof(p->consts) / sizeof(p->consts[0])) {
        set_error(p, "too many compile-time constants");
        return 0;
    }
    p->consts[p->const_count].name = ess_strndup(name, strlen(name));
    p->consts[p->const_count].value = value;
    ++p->const_count;
    return 1;
}

/* Releases the compile-time constant table when the parse finishes. */
static void const_free_table(Parser *p)
{
    size_t i;

    for (i = 0; i < p->const_count; ++i) {
        free(p->consts[i].name);
        p->consts[i].name = NULL;
    }
    p->const_count = 0;
}

static int const_eval(Parser *p, const Expr *expr, long long *out)
{
    long long left;
    long long right;

    switch (expr->kind) {
    case EXPR_INT:
        *out = expr->int_value;
        return 1;
    case EXPR_IDENT:
        return const_lookup(p, expr->name, out);
    case EXPR_FIELD:
        if (expr->name != NULL && expr->field != NULL) {
            char combined[256];
            snprintf(combined, sizeof(combined), "%s.%s", expr->name, expr->field);
            return const_lookup(p, combined, out);
        }
        return 0;
    case EXPR_UNARY:
        if (!const_eval(p, expr->sub, &left)) {
            return 0;
        }
        if (expr->op == UNOP_NEG) *out = -left;
        else if (expr->op == UNOP_NOT) *out = !left;
        else *out = ~left;
        return 1;
    case EXPR_BINARY:
        if (!const_eval(p, expr->sub, &left) ||
            !const_eval(p, expr->right, &right)) {
            return 0;
        }
        switch (expr->op) {
        case BINOP_ADD: *out = left + right; break;
        case BINOP_SUB: *out = left - right; break;
        case BINOP_MUL: *out = left * right; break;
        case BINOP_DIV:
            if (right == 0) { set_error(p, "division by zero in constant"); return 0; }
            *out = left / right; break;
        case BINOP_MOD:
            if (right == 0) { set_error(p, "division by zero in constant"); return 0; }
            *out = left % right; break;
        case BINOP_SHL: *out = left << right; break;
        case BINOP_SHR: *out = left >> right; break;
        case BINOP_AND: *out = left & right; break;
        case BINOP_OR:  *out = left | right; break;
        case BINOP_XOR: *out = left ^ right; break;
        case BINOP_EQ:  *out = left == right; break;
        case BINOP_NE:  *out = left != right; break;
        case BINOP_LT:  *out = left < right; break;
        case BINOP_LE:  *out = left <= right; break;
        case BINOP_GT:  *out = left > right; break;
        case BINOP_GE:  *out = left >= right; break;
        default: return 0;
        }
        return 1;
    default:
        return 0;
    }
}

static void free_expr(Expr *expr)
{
    size_t i;
    if (expr->sub != NULL) {
        free_expr(expr->sub);
        free(expr->sub);
        expr->sub = NULL;
    }
    if (expr->right != NULL) {
        free_expr(expr->right);
        free(expr->right);
        expr->right = NULL;
    }
    for (i = 0; i < expr->item_count; ++i) {
        free_expr(expr->items[i]);
        free(expr->items[i]);
    }
    free(expr->items);
    for (i = 0; i < expr->item_count; ++i) {
        if (expr->item_names != NULL) {
            free(expr->item_names[i]);
        }
    }
    free(expr->item_names);
    for (i = 0; i < expr->arg_count; ++i) {
        free_expr(expr->args[i]);
        free(expr->args[i]);
    }
    free(expr->args);
    free(expr->field);
    if (expr->kind == EXPR_IDENT || expr->kind == EXPR_INDEX ||
        expr->kind == EXPR_MOVE || expr->kind == EXPR_BITPACK ||
        expr->kind == EXPR_FIELD || expr->kind == EXPR_BUILTIN ||
        expr->kind == EXPR_CALL || expr->kind == EXPR_SIZEOF) {
        free(expr->name);
    }
}

static void free_stmt_content(Stmt *stmt)
{
    size_t i;
    free(stmt->name);
    free(stmt->reg_name);
    free(stmt->type_name);
    free(stmt->field);
    free_expr(&stmt->value);
    free_expr(&stmt->index);
    free_expr(&stmt->cond);
    for (i = 0; i < stmt->arg_count; ++i) {
        free_expr(&stmt->args[i]);
    }
    free(stmt->args);
    for (i = 0; i < stmt->byte_count; ++i) {
        free_expr(&stmt->bytes[i]);
    }
    free(stmt->bytes);
    for (i = 0; i < stmt->asm_count; ++i) {
        free(stmt->asm_lines[i]);
    }
    free(stmt->asm_lines);
    for (i = 0; i < stmt->body_count; ++i) {
        free_stmt_content(&stmt->body[i]);
    }
    free(stmt->body);
    for (i = 0; i < stmt->else_count; ++i) {
        free_stmt_content(&stmt->else_body[i]);
    }
    free(stmt->else_body);
    for (i = 0; i < stmt->case_count; ++i) {
        size_t j;
        for (j = 0; j < stmt->cases[i].body_count; ++j) {
            free_stmt_content(&stmt->cases[i].body[j]);
        }
        free(stmt->cases[i].body);
    }
    free(stmt->cases);
    free(stmt->inits);
}

static int expect(Parser *p, TokenKind kind, const char *what, const Token **out)
{
    const Token *token = peek(p);
    if (token->kind != kind) {
        set_error(p, "line %d: expected %s, found %s", token->line, what,
                  token_kind_name(token->kind));
        return 0;
    }
    if (out != NULL) {
        *out = token;
    }
    ++p->pos;
    return 1;
}

static int parse_type_spec(Parser *p, TypeSpec *out)
{
    const Token *token = peek(p);
    TypeSpec inner;

    memset(out, 0, sizeof(*out));
    out->endian = ENDIAN_DEFAULT;
    out->elem_type = TYPE_INVALID;

    if (token->kind != TOK_IDENT) {
        set_error(p, "line %d: expected type", token->line);
        return 0;
    }
    if (strcmp(token->text, "str") == 0) {
        out->type = TYPE_STR;
        out->width = 8;
        ++p->pos;
        goto suffix;
    }
    if (strcmp(token->text, "u8") == 0 || strcmp(token->text, "u16") == 0 ||
        strcmp(token->text, "u64") == 0) {
        out->width = token->text[1] == '8' ? 8 : (token->text[1] == '1' ? 16 : 64);
        out->type = out->width == 8 ? TYPE_U8
                  : (out->width == 16 ? TYPE_U16 : TYPE_U64);
        ++p->pos;
        goto suffix;
    }
    if ((token->text[0] == 'b' || token->text[0] == 'l') &&
        token->text[1] == 'e' && token->text[2] == '_') {
        const char *digits = token->text + 3;
        if (strcmp(digits, "u16") == 0) {
            out->width = 16;
            out->type = TYPE_U16;
        } else if (strcmp(digits, "u32") == 0) {
            out->width = 32;
            out->type = TYPE_UINT;
        } else if (strcmp(digits, "u64") == 0) {
            out->width = 64;
            out->type = TYPE_U64;
        } else {
            set_error(p, "line %d: unknown type '%s'", token->line, token->text);
            return 0;
        }
        out->endian = token->text[0] == 'b' ? ENDIAN_BIG : ENDIAN_LITTLE;
        ++p->pos;
        goto suffix;
    }
    if (token->text[0] == 'u' && isdigit((unsigned char)token->text[1])) {
        out->width = atoi(token->text + 1);
        if (out->width < 1 || out->width > 64) {
            set_error(p, "line %d: width must be 1..64", token->line);
            return 0;
        }
        out->type = TYPE_UINT;
        ++p->pos;
        goto suffix;
    }
    if (strcmp(token->text, "bin") == 0) {
        const Token *size;
        ++p->pos;
        if (!expect(p, TOK_LT, "'<'", NULL) ||
            !expect(p, TOK_INT, "bit width", &size) ||
            !expect(p, TOK_GT, "'>'", NULL)) {
            return 0;
        }
        out->width = (int)size->int_value;
        if (out->width < 1 || out->width > 64) {
            set_error(p, "line %d: width must be 1..64", token->line);
            return 0;
        }
        out->type = TYPE_BIN;
        goto suffix;
    }
    if (strcmp(token->text, "ptr") == 0) {
        ++p->pos;
        if (!expect(p, TOK_LT, "'<'", NULL) || !parse_type_spec(p, &inner)) {
            return 0;
        }
        if (inner.array_count != 0) {
            set_error(p, "line %d: pointer target cannot be an array", token->line);
            free(inner.struct_name);
            return 0;
        }
        if (inner.type == TYPE_STRUCT) {
            out->type = TYPE_PTR;
            out->width = 64;
            out->struct_name = inner.struct_name;
            inner.struct_name = NULL;
        } else if ((inner.type == TYPE_U8 || inner.type == TYPE_U16 ||
                    inner.type == TYPE_UINT || inner.type == TYPE_U64) &&
                   (inner.width == 8 || inner.width == 16 ||
                    inner.width == 32 || inner.width == 64)) {
            out->type = TYPE_PTR;
            out->width = inner.width;
            out->endian = inner.endian;
        } else {
            set_error(p, "line %d: pointer target must be u8/u16/u32/u64 or a struct",
                      token->line);
            free(inner.struct_name);
            return 0;
        }
        if (!expect(p, TOK_GT, "'>'", NULL)) {
            free(out->struct_name);
            out->struct_name = NULL;
            return 0;
        }
        goto suffix;
    }
    if (strcmp(token->text, "vec") == 0) {
        ++p->pos;
        if (!expect(p, TOK_LT, "'<'", NULL) || !parse_type_spec(p, &inner)) {
            return 0;
        }
        if (inner.array_count != 0 || inner.type == TYPE_STRUCT ||
            !((inner.type == TYPE_U8 || inner.type == TYPE_U16 ||
               inner.type == TYPE_UINT || inner.type == TYPE_U64) &&
              (inner.width == 8 || inner.width == 16 ||
               inner.width == 32 || inner.width == 64))) {
            set_error(p, "line %d: vec<T> element must be u8/u16/u32/u64",
                      token->line);
            free(inner.struct_name);
            return 0;
        }
        if (!expect(p, TOK_GT, "'>'", NULL)) {
            return 0;
        }
        out->type = TYPE_VEC;
        out->width = 8;
        out->endian = ENDIAN_DEFAULT;
        out->elem_type = (int)inner.type;
        out->elem_width = inner.width;
        goto suffix;
    }

    /* An identifier that is not a builtin scalar names a struct. The analyzer
     * resolves it against the top-level declarations. */
    out->type = TYPE_STRUCT;
    out->struct_name = ess_strndup(token->text, strlen(token->text));
    ++p->pos;

suffix:
    if (peek(p)->kind == TOK_LBRACKET) {
        long long length = 0;
        int have_length = 0;
        ++p->pos;
        if (peek(p)->kind == TOK_INT) {
            length = peek(p)->int_value;
            ++p->pos;
            have_length = 1;
        } else if (peek(p)->kind == TOK_IDENT) {
            if (p->pos + 2 < p->count &&
                p->tokens[p->pos + 1].kind == TOK_DOT &&
                p->tokens[p->pos + 2].kind == TOK_IDENT) {
                char combined[256];
                snprintf(combined, sizeof(combined), "%s.%s",
                         peek(p)->text, p->tokens[p->pos + 2].text);
                have_length = const_lookup(p, combined, &length);
                if (have_length) {
                    p->pos += 3;
                }
            }
            if (!have_length) {
                have_length = const_lookup(p, peek(p)->text, &length);
                if (have_length) {
                    ++p->pos;
                }
            }
        }
        if (!have_length) {
            set_error(p, "line %d: array length must be a constant",
                      peek(p)->line);
            free(out->struct_name);
            out->struct_name = NULL;
            return 0;
        }
        if (!expect(p, TOK_RBRACKET, "']'", NULL)) {
            free(out->struct_name);
            out->struct_name = NULL;
            return 0;
        }
        if (length <= 0) {
            set_error(p, "line %d: array length must be positive", token->line);
            free(out->struct_name);
            out->struct_name = NULL;
            return 0;
        }
        out->array_count = (size_t)length;
        if (peek(p)->kind == TOK_LBRACKET) {
            set_error(p, "line %d: multi-dimensional arrays are not supported",
                      token->line);
            free(out->struct_name);
            out->struct_name = NULL;
            return 0;
        }
    }
    return 1;
}

static int add_pack_item(Expr *expr, Expr *item)
{
    expr->items = (Expr **)ess_realloc(expr->items, (expr->item_count + 1) * sizeof(*expr->items));
    expr->items[expr->item_count++] = item;
    return 1;
}

/* Returns the required argument count, or -1 for a non-builtin name. */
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

static int add_call_arg(Expr *expr, Expr *arg)
{
    expr->args = (Expr **)ess_realloc(expr->args,
                                      (expr->arg_count + 1) * sizeof(*expr->args));
    expr->args[expr->arg_count++] = arg;
    return 1;
}

static int parse_expr(Parser *p, Expr *out);

static int parse_primary(Parser *p, Expr *out)
{
    const Token *token = peek(p);
    Expr *sub;

    memset(out, 0, sizeof(*out));
    out->line = token->line;
    out->arena_id = -1;

    if (token->kind == TOK_MOVE) {
        const Token *name;
        ++p->pos;
        if (!expect(p, TOK_IDENT, "name after 'move'", &name)) {
            return 0;
        }
        out->kind = EXPR_MOVE;
        out->name = ess_strndup(name->text, strlen(name->text));
        return 1;
    }
    if (token->kind == TOK_IDENT && p->pos + 1 < p->count &&
        p->tokens[p->pos + 1].kind == TOK_LPAREN) {
        int expected = builtin_argc(token->text);
        if (expected >= 0) {
            int i;
            ++p->pos; /* name */
            ++p->pos; /* '(' */
            out->kind = EXPR_BUILTIN;
            out->name = ess_strndup(token->text, strlen(token->text));
            for (i = 0; i < expected; ++i) {
                Expr *arg = (Expr *)ess_malloc(sizeof(*arg));
                if (!parse_expr(p, arg) ||
                    (i + 1 < expected ? peek(p)->kind != TOK_COMMA : 0)) {
                    free_expr(arg);
                    free(arg);
                    free_expr(out);
                    return 0;
                }
                if (i + 1 < expected) {
                    ++p->pos;
                }
                add_call_arg(out, arg);
            }
            if (!expect(p, TOK_RPAREN, "')' after builtin call", NULL)) {
                free_expr(out);
                return 0;
            }
            return 1;
        }
    }

    if (token->kind == TOK_LPAREN) {
        ++p->pos;
        if (!parse_expr(p, out) ||
            !expect(p, TOK_RPAREN, "')' after expression", NULL)) {
            free_expr(out);
            return 0;
        }
        return 1;
    }

    if (token->kind == TOK_LBRACKET) {
        out->kind = EXPR_ARRAY_LIT;
        ++p->pos;
        if (peek(p)->kind != TOK_RBRACKET) {
            for (;;) {
                Expr *item = (Expr *)ess_malloc(sizeof(*item));
                if (!parse_expr(p, item)) {
                    free(item);
                    free_expr(out);
                    return 0;
                }
                out->items = (Expr **)ess_realloc(
                    out->items, (out->item_count + 1) * sizeof(*out->items));
                out->items[out->item_count++] = item;
                if (peek(p)->kind != TOK_COMMA) {
                    break;
                }
                ++p->pos;
            }
        }
        if (!expect(p, TOK_RBRACKET, "']'", NULL)) {
            free_expr(out);
            return 0;
        }
        return 1;
    }

    if (token->kind == TOK_INT) {
        out->kind = EXPR_INT;
        out->int_value = token->int_value;
        ++p->pos;
        return 1;
    }
    if (token->kind == TOK_STR) {
        out->kind = EXPR_STRING;
        out->string_index = ast_add_string(p->program, token->str, token->str_len);
        out->string_length = token->str_len;
        ++p->pos;
        return 1;
    }
    if (token->kind == TOK_IDENT) {
        if (strcmp(token->text, "sizeof") == 0 && p->pos + 1 < p->count &&
            p->tokens[p->pos + 1].kind == TOK_LPAREN) {
            out->kind = EXPR_SIZEOF;
            ++p->pos;
            if (!expect(p, TOK_LPAREN, "'(' after 'sizeof'", NULL)) {
                return 0;
            }
            if (peek(p)->kind == TOK_IDENT && p->pos + 1 < p->count &&
                p->tokens[p->pos + 1].kind == TOK_RPAREN) {
                out->name = ess_strndup(peek(p)->text, strlen(peek(p)->text));
                ++p->pos;
            } else {
                sub = (Expr *)ess_malloc(sizeof(*sub));
                if (!parse_expr(p, sub)) {
                    free_expr(sub);
                    free(sub);
                    return 0;
                }
                out->sub = sub;
            }
            if (!expect(p, TOK_RPAREN, "')' after sizeof", NULL)) {
                free_expr(out);
                return 0;
            }
            return 1;
        }
        if (strcmp(token->text, "alloc") == 0 && p->pos + 1 < p->count &&
            p->tokens[p->pos + 1].kind == TOK_LPAREN) {
            out->kind = EXPR_ALLOC;
            ++p->pos;
            if (!expect(p, TOK_LPAREN, "'(' after 'alloc'", NULL)) {
                return 0;
            }
            sub = (Expr *)ess_malloc(sizeof(*sub));
            if (!parse_primary(p, sub) || !expect(p, TOK_RPAREN, "')' after alloc size", NULL)) {
                free_expr(sub);
                free(sub);
                return 0;
            }
            out->sub = sub;
            return 1;
        }
        if (strcmp(token->text, "bitpack") == 0 && p->pos + 1 < p->count &&
            p->tokens[p->pos + 1].kind == TOK_LPAREN) {
            const Token *name;
            Expr *arg;
            out->kind = EXPR_BITPACK;
            ++p->pos;
            if (!expect(p, TOK_LPAREN, "'(' after 'bitpack'", NULL) ||
                !expect(p, TOK_IDENT, "bitstruct name", &name)) {
                return 0;
            }
            out->name = ess_strndup(name->text, strlen(name->text));
            if (!expect(p, TOK_COMMA, "',' after bitstruct name", NULL)) {
                return 0;
            }
            if (peek(p)->kind != TOK_RPAREN) {
                for (;;) {
                    arg = (Expr *)ess_malloc(sizeof(*arg));
                    if (!parse_primary(p, arg)) {
                        free(arg);
                        return 0;
                    }
                    add_pack_item(out, arg);
                    if (peek(p)->kind != TOK_COMMA) {
                        break;
                    }
                    ++p->pos;
                }
            }
            if (!expect(p, TOK_RPAREN, "')' after bitpack arguments", NULL)) {
                return 0;
            }
            return 1;
        }
        if (p->pos + 1 < p->count && p->tokens[p->pos + 1].kind == TOK_LPAREN) {
            /* Call to a user-defined function: the analyzer resolves the name
             * and checks the argument count against the declaration. */
            ++p->pos; /* name */
            ++p->pos; /* '(' */
            out->kind = EXPR_CALL;
            out->name = ess_strndup(token->text, strlen(token->text));
            if (peek(p)->kind != TOK_RPAREN) {
                for (;;) {
                    Expr *arg = (Expr *)ess_malloc(sizeof(*arg));
                    if (!parse_expr(p, arg)) {
                        free_expr(arg);
                        free(arg);
                        free_expr(out);
                        return 0;
                    }
                    add_call_arg(out, arg);
                    if (peek(p)->kind != TOK_COMMA) {
                        break;
                    }
                    ++p->pos;
                }
            }
            if (!expect(p, TOK_RPAREN, "')' after call arguments", NULL)) {
                free_expr(out);
                return 0;
            }
            return 1;
        }
        out->kind = EXPR_IDENT;
        out->name = ess_strndup(token->text, strlen(token->text));
        ++p->pos;
        {
            long long constant;
            if (const_lookup(p, out->name, &constant)) {
                free(out->name);
                out->name = NULL;
                out->kind = EXPR_INT;
                out->int_value = constant;
                return 1;
            }
        }
        if (peek(p)->kind == TOK_LBRACE &&
            ast_find_struct(p->program, out->name) != NULL) {
            out->kind = EXPR_STRUCT_LIT;
            ++p->pos; /* '{' */
            if (peek(p)->kind != TOK_RBRACE) {
                for (;;) {
                    const Token *field_name;
                    Expr *item;
                    if (!expect(p, TOK_IDENT, "field name", &field_name) ||
                        !expect(p, TOK_COLON, "':' after field name", NULL)) {
                        free_expr(out);
                        return 0;
                    }
                    item = (Expr *)ess_malloc(sizeof(*item));
                    if (!parse_expr(p, item)) {
                        free(item);
                        free_expr(out);
                        return 0;
                    }
                    out->items = (Expr **)ess_realloc(
                        out->items, (out->item_count + 1) * sizeof(*out->items));
                    out->items[out->item_count] = item;
                    out->item_names = (char **)ess_realloc(
                        out->item_names,
                        (out->item_count + 1) * sizeof(*out->item_names));
                    out->item_names[out->item_count] =
                        ess_strndup(field_name->text, strlen(field_name->text));
                    ++out->item_count;
                    if (peek(p)->kind != TOK_COMMA) {
                        break;
                    }
                    ++p->pos;
                    if (peek(p)->kind == TOK_RBRACE) {
                        break;
                    }
                }
            }
            if (!expect(p, TOK_RBRACE, "'}' after struct literal", NULL)) {
                free_expr(out);
                return 0;
            }
            return 1;
        }
        if (peek(p)->kind == TOK_LBRACKET) {
            out->kind = EXPR_INDEX;
            ++p->pos;
            sub = (Expr *)ess_malloc(sizeof(*sub));
            if (!parse_expr(p, sub) || !expect(p, TOK_RBRACKET, "']'", NULL)) {
                free_expr(out);
                free_expr(sub);
                free(sub);
                return 0;
            }
            out->sub = sub;
        }
        if (peek(p)->kind == TOK_DOT) {
            const Token *field_name;
            ++p->pos;
            if (!expect(p, TOK_IDENT, "field name after '.'", &field_name)) {
                free_expr(out);
                return 0;
            }
            if (out->kind == EXPR_IDENT && out->sub == NULL &&
                out->name != NULL) {
                char combined[256];
                long long constant;
                snprintf(combined, sizeof(combined), "%s.%s",
                         out->name, field_name->text);
                if (const_lookup(p, combined, &constant)) {
                    free(out->name);
                    out->name = NULL;
                    out->kind = EXPR_INT;
                    out->int_value = constant;
                    return 1;
                }
            }
            /* Keep `sub` when the base was indexed: pts[1].x becomes FIELD
             * with name=pts, sub=index and field=x. */
            out->kind = EXPR_FIELD;
            out->field = ess_strndup(field_name->text, strlen(field_name->text));
        }
        return 1;
    }
    set_error(p, "line %d: expected expression", token->line);
    return 0;
}

typedef int (*ParseFn)(Parser *p, Expr *out);
typedef int (*OpMap)(TokenKind kind, int *out);

static int make_binary(Expr *left, int op, Expr *right, Expr *out)
{
    Expr bin;
    memset(&bin, 0, sizeof(bin));
    bin.kind = EXPR_BINARY;
    bin.op = op;
    bin.line = left->line;
    bin.sub = (Expr *)ess_malloc(sizeof(*bin.sub));
    *bin.sub = *left;
    bin.right = right;
    *out = bin;
    return 1;
}

/* Left-associative binary level: parse `next`, then fold any operator that
 * `map` recognizes into a BINARY node. */
static int binary_level(Parser *p, Expr *out, ParseFn next, OpMap map)
{
    Expr left;
    int op;
    if (!next(p, &left)) {
        return 0;
    }
    while (map(peek(p)->kind, &op)) {
        Expr *right = (Expr *)ess_malloc(sizeof(*right));
        ++p->pos;
        if (!next(p, right)) {
            free(right);
            free_expr(&left);
            return 0;
        }
        make_binary(&left, op, right, &left);
    }
    *out = left;
    return 1;
}

static int mul_op(TokenKind kind, int *out)
{
    switch (kind) {
    case TOK_STAR:    *out = BINOP_MUL; return 1;
    case TOK_SLASH:   *out = BINOP_DIV; return 1;
    case TOK_PERCENT: *out = BINOP_MOD; return 1;
    default: return 0;
    }
}

static int add_op(TokenKind kind, int *out)
{
    switch (kind) {
    case TOK_PLUS:  *out = BINOP_ADD; return 1;
    case TOK_MINUS: *out = BINOP_SUB; return 1;
    default: return 0;
    }
}

static int shift_op(TokenKind kind, int *out)
{
    switch (kind) {
    case TOK_SHL: *out = BINOP_SHL; return 1;
    case TOK_SHR: *out = BINOP_SHR; return 1;
    default: return 0;
    }
}

static int bitand_op(TokenKind kind, int *out)
{
    if (kind == TOK_AMP) { *out = BINOP_AND; return 1; }
    return 0;
}

static int bitxor_op(TokenKind kind, int *out)
{
    if (kind == TOK_CARET) { *out = BINOP_XOR; return 1; }
    return 0;
}

static int bitor_op(TokenKind kind, int *out)
{
    if (kind == TOK_PIPE) { *out = BINOP_OR; return 1; }
    return 0;
}

static int comparison_op(TokenKind kind, int *out)
{
    switch (kind) {
    case TOK_EQEQ: *out = BINOP_EQ; return 1;
    case TOK_NE:   *out = BINOP_NE; return 1;
    case TOK_LT:   *out = BINOP_LT; return 1;
    case TOK_LE:   *out = BINOP_LE; return 1;
    case TOK_GT:   *out = BINOP_GT; return 1;
    case TOK_GE:   *out = BINOP_GE; return 1;
    default: return 0;
    }
}

static int parse_unary(Parser *p, Expr *out)
{
    const Token *token = peek(p);

    if (token->kind == TOK_MINUS || token->kind == TOK_BANG ||
        token->kind == TOK_TILDE) {
        int op = token->kind == TOK_MINUS ? UNOP_NEG
               : (token->kind == TOK_BANG ? UNOP_NOT : UNOP_BNOT);
        Expr *operand = (Expr *)ess_malloc(sizeof(*operand));

        ++p->pos;
        if (!parse_unary(p, operand)) {
            free(operand);
            return 0;
        }
        memset(out, 0, sizeof(*out));
        out->kind = EXPR_UNARY;
        out->op = op;
        out->line = token->line;
        out->arena_id = -1;
        out->sub = operand;
        return 1;
    }
    return parse_primary(p, out);
}

static int parse_mul(Parser *p, Expr *out)
{
    return binary_level(p, out, parse_unary, mul_op);
}

static int parse_add(Parser *p, Expr *out)
{
    return binary_level(p, out, parse_mul, add_op);
}

static int parse_shift(Parser *p, Expr *out)
{
    return binary_level(p, out, parse_add, shift_op);
}

static int parse_bitand(Parser *p, Expr *out)
{
    return binary_level(p, out, parse_shift, bitand_op);
}

static int parse_bitxor(Parser *p, Expr *out)
{
    return binary_level(p, out, parse_bitand, bitxor_op);
}

static int parse_bitor(Parser *p, Expr *out)
{
    return binary_level(p, out, parse_bitxor, bitor_op);
}

static int parse_expr(Parser *p, Expr *out)
{
    return binary_level(p, out, parse_bitor, comparison_op);
}


/* ---------------- direct file inclusion (`use "path";`) ---------------- */

static int file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return 0;
    }
    fclose(f);
    return 1;
}

static int path_is_absolute(const char *path)
{
    if (path == NULL || path[0] == '\0') {
        return 0;
    }
    if (path[0] == '/' || path[0] == '\\') {
        return 1;
    }
    /* Windows drive letters: C:\... or C:/... */
    if (isalpha((unsigned char)path[0]) && path[1] == ':') {
        return 1;
    }
    return 0;
}

/* Lexical normalization: unify separators, drop ".", resolve ".." where a
 * previous segment can absorb it, preserve a leading root or drive prefix. */
static char *normalize_path(const char *orig)
{
    int is_abs;
    int has_drive = 0;
    int drive_abs = 0;
    char drive[3];
    char *copy;
    char *scan;
    char *p;
    char **segs = NULL;
    size_t seg_count = 0;
    size_t i;
    size_t total;
    char *out;
    char *w;

    if (orig == NULL || orig[0] == '\0') {
        return ess_strndup(".", 1);
    }

    copy = ess_strndup(orig, strlen(orig));
    for (p = copy; *p != '\0'; ++p) {
        if (*p == '\\') {
            *p = '/';
        }
    }

    drive[0] = '\0';
    scan = copy;
    if (isalpha((unsigned char)copy[0]) && copy[1] == ':') {
        has_drive = 1;
        drive[0] = copy[0];
        drive[1] = ':';
        drive[2] = '\0';
        scan = copy + 2;
        if (scan[0] == '/') {
            drive_abs = 1;
            ++scan;
        }
    }
    is_abs = copy[0] == '/' || drive_abs;
    if (copy[0] == '/' && scan == copy) {
        ++scan;
    }

    p = scan;
    while (*p != '\0') {
        char *start;
        size_t len;
        while (*p == '/') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        start = p;
        while (*p != '/' && *p != '\0') {
            ++p;
        }
        len = (size_t)(p - start);
        if (len == 1 && start[0] == '.') {
            continue;
        }
        if (len == 2 && start[0] == '.' && start[1] == '.') {
            if (seg_count > 0 && strcmp(segs[seg_count - 1], "..") != 0) {
                free(segs[seg_count - 1]);
                --seg_count;
                continue;
            }
            if (is_abs) {
                continue;
            }
        }
        segs = (char **)ess_realloc(segs, (seg_count + 1) * sizeof(*segs));
        segs[seg_count++] = ess_strndup(start, len);
    }
    free(copy);

    total = 1;
    if (has_drive) {
        total += 2;
    }
    if (is_abs) {
        total += 1;
    }
    for (i = 0; i < seg_count; ++i) {
        total += strlen(segs[i]) + (i + 1 < seg_count ? 1 : 0);
    }
    /* separator between root/drive and first segment */
    if (seg_count > 0 && (is_abs || has_drive)) {
        total += 1;
    }

    out = (char *)ess_malloc(total + 4);
    w = out;
    if (has_drive) {
        *w++ = drive[0];
        *w++ = ':';
    }
    if (is_abs) {
        *w++ = '/';
    }
    for (i = 0; i < seg_count; ++i) {
        size_t len = strlen(segs[i]);
        if (i > 0 || is_abs || has_drive) {
            *w++ = '/';
        }
        memcpy(w, segs[i], len);
        w += len;
        free(segs[i]);
    }
    *w = '\0';
    free(segs);

    if (w == out) {
        memcpy(out, ".", 2);
    }
    /* C: root without any segments keeps its trailing slash if present. */
    return out;
}

static char *path_dirname_dup(const char *path)
{
    const char *slash1;
    const char *slash2;
    const char *slash;
    size_t len;

    slash1 = strrchr(path, '/');
    slash2 = strrchr(path, '\\');
    slash = slash1;
    if (slash2 != NULL && (slash == NULL || slash2 > slash)) {
        slash = slash2;
    }
    if (slash == NULL) {
        return NULL;
    }
    len = (size_t)(slash - path);
    if (len == 0) {
        len = 1; /* root directory */
    }
    return ess_strndup(path, len);
}

/* Last-resort root for `use` paths: a directory holding the bundled `lib/`
 * modules, set once from main() before parsing. */
static char *lib_search_dir = NULL;

void parser_set_lib_dir(const char *dir)
{
    free(lib_search_dir);
    lib_search_dir = NULL;
    if (dir == NULL || dir[0] == '\0') {
        return;
    }
    lib_search_dir = ess_strndup(dir, strlen(dir));
}

static char *try_relative(const char *dir, const char *req_path)
{
    size_t dir_len = strlen(dir);
    size_t req_len = strlen(req_path);
    int need_sep = dir_len > 0 && dir[dir_len - 1] != '/' && dir[dir_len - 1] != '\\';
    char *joined = (char *)ess_malloc(dir_len + (size_t)(need_sep ? 1 : 0) + req_len + 1);
    char *norm;

    memcpy(joined, dir, dir_len);
    if (need_sep) {
        joined[dir_len] = '/';
    }
    memcpy(joined + dir_len + (size_t)(need_sep ? 1 : 0), req_path, req_len + 1);
    norm = normalize_path(joined);
    free(joined);
    if (file_exists(norm)) {
        return norm;
    }
    free(norm);
    return NULL;
}

static char *resolve_include_path(const char *current_file, const char *req_path)
{
    char *candidate;

    if (req_path == NULL || req_path[0] == '\0') {
        return NULL;
    }

    if (path_is_absolute(req_path)) {
        candidate = normalize_path(req_path);
        if (file_exists(candidate)) {
            return candidate;
        }
        free(candidate);
        return NULL;
    }

    /* Relative to the directory of the including file first. */
    if (current_file != NULL) {
        char *dir = path_dirname_dup(current_file);
        if (dir != NULL) {
            char *found = try_relative(dir, req_path);
            free(dir);
            if (found != NULL) {
                return found;
            }
        }
    }

    /* Fall back to the working directory. */
    candidate = normalize_path(req_path);
    if (file_exists(candidate)) {
        return candidate;
    }
    free(candidate);

    /* Last, the compiler's own search root (the directory holding `essc` for
     * a portable layout, <prefix>/share/e-lang for a prefix install), so
     * `use "lib/hash.ess"` resolves from any working directory. */
    if (lib_search_dir != NULL) {
        return try_relative(lib_search_dir, req_path);
    }
    return NULL;
}

static char *read_include_file(const char *path)
{
    FILE *file = fopen(path, "rb");
    char *source;
    long length;

    if (file == NULL) {
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) < 0 ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    source = (char *)ess_malloc((size_t)length + 1);
    if (fread(source, 1, (size_t)length, file) != (size_t)length) {
        free(source);
        fclose(file);
        return NULL;
    }
    source[length] = '\0';
    fclose(file);
    return source;
}

static int include_path_equal(const char *a, const char *b)
{
#ifdef _WIN32
    /* Windows file names are case-insensitive; separators are normalized. */
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return 0;
        }
        ++a;
        ++b;
    }
    return *a == *b;
#else
    return strcmp(a, b) == 0;
#endif
}

static int include_in_list(char *const *list, size_t count, const char *path)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        if (include_path_equal(list[i], path)) {
            return 1;
        }
    }
    return 0;
}

static int parse_unit(Parser *parser);
static int parse_stmt(Parser *p, Stmt *out);
static int parse_const(Parser *p);

static int parse_use(Parser *p)
{
    const Token *path_tok;
    char *req_path;
    char *resolved;
    char *source;
    TokenList tokens;
    Parser sub;
    char lex_err[256];
    int use_line;

    use_line = peek(p)->line;
    ++p->pos; /* 'use' */
    if (!expect(p, TOK_STR, "module path string after 'use'", &path_tok) ||
        !expect(p, TOK_SEMI, "';' after module path", NULL)) {
        return 0;
    }

    req_path = ess_strndup((const char *)path_tok->str, path_tok->str_len);
    resolved = resolve_include_path(p->source_path, req_path);
    if (resolved == NULL) {
        set_error(p, "line %d: cannot open included file '%s'", use_line, req_path);
        free(req_path);
        return 0;
    }
    free(req_path);

    if (p->includes->active_count > 0 &&
        include_in_list(p->includes->active, p->includes->active_count, resolved)) {
        set_error(p, "line %d: circular include '%s'", use_line, resolved);
        free(resolved);
        return 0;
    }
    if (include_in_list(p->includes->done, p->includes->done_count, resolved)) {
        free(resolved);
        return 1;
    }
    if (p->includes->active_count >= MAX_INCLUDE_STACK) {
        set_error(p, "line %d: include nesting too deep", use_line);
        free(resolved);
        return 0;
    }
    if (p->includes->done_count >= MAX_INCLUDED_FILES) {
        set_error(p, "line %d: too many included files", use_line);
        free(resolved);
        return 0;
    }

    source = read_include_file(resolved);
    if (source == NULL) {
        set_error(p, "line %d: cannot read included file '%s'", use_line, resolved);
        free(resolved);
        return 0;
    }

    memset(&tokens, 0, sizeof(tokens));
    if (!lexer_tokenize(source, &tokens, lex_err, sizeof(lex_err))) {
        set_error(p, "%s: %s", resolved, lex_err);
        free(source);
        free(resolved);
        return 0;
    }

    p->includes->active[p->includes->active_count++] = resolved;
    memset(&sub, 0, sizeof(sub));
    sub.tokens = tokens.items;
    sub.count = tokens.count;
    sub.source_path = resolved;
    sub.includes = p->includes;
    sub.program = p->program;

    if (!parse_unit(&sub)) {
        --p->includes->active_count;
        set_error(p, "%s: %s", resolved, sub.error);
        lexer_free(&tokens);
        free(source);
        free(resolved);
        return 0;
    }

    --p->includes->active_count;
    p->includes->done[p->includes->done_count++] = resolved;
    lexer_free(&tokens);
    free(source);
    return 1;
}

static int opcode_for(const char *name, long long *out)
{
    static const struct {
        const char *name;
        long long code;
    } table[] = {
        { "nop", 0x90 }, { "int3", 0xCC }, { "hlt", 0xF4 },
        { "cli", 0xFA }, { "sti", 0xFB }, { "cld", 0xFC },
        { "std", 0xFD }, { "ret", 0xC3 }
    };
    size_t i;
    for (i = 0; i < sizeof(table) / sizeof(table[0]); ++i) {
        if (strcmp(name, table[i].name) == 0) {
            *out = table[i].code;
            return 1;
        }
    }
    return 0;
}


static int parse_block_body(Parser *p, Stmt *owner)
{
    while (peek(p)->kind != TOK_RBRACE) {
        Stmt stmt;
        if (peek(p)->kind == TOK_EOF) {
            set_error(p, "line %d: expected '}'", peek(p)->line);
            return 0;
        }
        if (!parse_stmt(p, &stmt)) {
            return 0;
        }
        ast_add_child_stmt(owner, stmt);
    }
    ++p->pos;
    return 1;
}

static int parse_stmt(Parser *p, Stmt *out)
{
    const Token *token = peek(p);
    const Token *name;
    Expr arg;

    memset(out, 0, sizeof(*out));
    out->line = token->line;

    if (token->kind == TOK_IDENT && strcmp(token->text, "const") == 0) {
        if (!parse_const(p)) {
            return 0;
        }
        /* Compile-time only: the declaration emits no runtime code. */
        out->kind = STMT_BLOCK;
        return 1;
    }

    if (token->kind == TOK_IDENT && strcmp(token->text, "switch") == 0) {
        ++p->pos;
        out->kind = STMT_SWITCH;
        if (!expect(p, TOK_LPAREN, "'(' after 'switch'", NULL) ||
            !parse_expr(p, &out->cond) ||
            !expect(p, TOK_RPAREN, "')' after switch value", NULL) ||
            !expect(p, TOK_LBRACE, "'{'", NULL)) {
            goto stmt_error;
        }
        while (peek(p)->kind != TOK_RBRACE) {
            SwitchCase sc;
            Stmt holder;
            memset(&sc, 0, sizeof(sc));
            memset(&holder, 0, sizeof(holder));
            sc.line = peek(p)->line;
            if (peek(p)->kind == TOK_EOF) {
                set_error(p, "line %d: expected '}'", peek(p)->line);
                goto stmt_error;
            }
            if (peek(p)->kind == TOK_IDENT &&
                strcmp(peek(p)->text, "case") == 0) {
                Expr label;
                ++p->pos;
                if (!parse_expr(p, &label)) {
                    goto stmt_error;
                }
                if (!const_eval(p, &label, &sc.value)) {
                    free_expr(&label);
                    set_error(p, "line %d: case label must be a constant",
                              sc.line);
                    goto stmt_error;
                }
                free_expr(&label);
            } else if (peek(p)->kind == TOK_IDENT &&
                       strcmp(peek(p)->text, "default") == 0) {
                ++p->pos;
                sc.is_default = 1;
            } else {
                set_error(p, "line %d: expected 'case' or 'default'",
                          peek(p)->line);
                goto stmt_error;
            }
            if (peek(p)->kind == TOK_COLON) {
                ++p->pos;
            } else if (peek(p)->kind == TOK_EQ &&
                       p->pos + 1 < p->count &&
                       p->tokens[p->pos + 1].kind == TOK_GT) {
                p->pos += 2;
            } else {
                set_error(p, "line %d: expected '=>' or ':'", peek(p)->line);
                goto stmt_error;
            }
            if (!expect(p, TOK_LBRACE, "'{'", NULL) ||
                !parse_block_body(p, &holder)) {
                goto stmt_error;
            }
            sc.body = holder.body;
            sc.body_count = holder.body_count;
            out->cases = (SwitchCase *)ess_realloc(
                out->cases, (out->case_count + 1) * sizeof(*out->cases));
            out->cases[out->case_count++] = sc;
        }
        ++p->pos; /* '}' */
        return 1;
    }

    if (token->kind == TOK_LET || token->kind == TOK_REG) {
        int is_reg = token->kind == TOK_REG;
        const Token *var;
        TypeSpec spec;
        ++p->pos;
        if (is_reg && !expect(p, TOK_IDENT, "register name", &name)) {
            return 0;
        }
        if (!expect(p, TOK_IDENT, "variable name", &var)) {
            return 0;
        }
        out->kind = is_reg ? STMT_REG : STMT_LET;
        out->name = ess_strndup(var->text, strlen(var->text));
        if (is_reg) {
            out->reg_name = ess_strndup(name->text, strlen(name->text));
        }
        if (!expect(p, TOK_COLON, "':'", NULL) || !parse_type_spec(p, &spec)) {
            goto stmt_error;
        }
        out->type = spec.type;
        out->width = spec.width;
        out->endian = spec.endian;
        out->elem_type = spec.elem_type;
        out->elem_width = spec.elem_width;
        out->type_name = spec.struct_name;
        out->array_count = spec.array_count;
        if (peek(p)->kind == TOK_EQ) {
            ++p->pos;
            if (!parse_expr(p, &out->value)) {
                goto stmt_error;
            }
            out->initialized = 1;
        } else if (!is_reg && (out->array_count > 0 ||
                               out->type == TYPE_STRUCT)) {
            /* Aggregates may be declared without an initializer; the backend
             * zero-fills their storage. */
        } else {
            set_error(p, "line %d: expected '='", peek(p)->line);
            goto stmt_error;
        }
        if (!expect(p, TOK_SEMI, "';'", NULL)) {
            goto stmt_error;
        }
        return 1;
    }

    if (token->kind == TOK_RET) {
        if (p->current_test != NULL) {
            set_error(p, "line %d: 'ret' is not allowed inside a test block",
                      token->line);
            return 0;
        }
        ++p->pos;
        out->kind = STMT_RET;
        if (peek(p)->kind == TOK_SEMI) {
            memset(&out->value, 0, sizeof(out->value));
            out->value.kind = EXPR_INT;
            out->value.line = token->line;
            out->value.arena_id = -1;
            ++p->pos;
            return 1;
        }
        if (!parse_expr(p, &out->value) || !expect(p, TOK_SEMI, "';'", NULL)) {
            goto stmt_error;
        }
        return 1;
    }

    if (token->kind == TOK_ASSERT) {
        char message[256];

        ++p->pos;
        out->kind = STMT_ASSERT;
        if (!expect(p, TOK_LPAREN, "'(' after 'assert'", NULL) ||
            !parse_expr(p, &out->cond) ||
            !expect(p, TOK_RPAREN, "')' after assert condition", NULL) ||
            !expect(p, TOK_SEMI, "';' after assert", NULL)) {
            goto stmt_error;
        }
        /* The runtime failure message is fixed at parse time so it carries
         * the test name and source line without any runtime formatting. */
        if (p->current_test != NULL) {
            snprintf(message, sizeof(message),
                     "essc: assert failed: test \"%s\", line %d\n",
                     p->current_test, out->line);
        } else {
            snprintf(message, sizeof(message),
                     "essc: assert failed: line %d\n", out->line);
        }
        out->name = ess_strndup(message, strlen(message));
        return 1;
    }

    if (token->kind == TOK_IF || token->kind == TOK_WHILE) {
        int is_if = token->kind == TOK_IF;
        ++p->pos;
        out->kind = is_if ? STMT_IF : STMT_WHILE;
        if (!expect(p, TOK_LPAREN, "'(' after control keyword", NULL) ||
            !parse_expr(p, &out->cond) ||
            !expect(p, TOK_RPAREN, "')' after condition", NULL) ||
            !expect(p, TOK_LBRACE, "'{'", NULL) ||
            !parse_block_body(p, out)) {
            goto stmt_error;
        }
        if (is_if && peek(p)->kind == TOK_ELSE) {
            Stmt otherwise;
            memset(&otherwise, 0, sizeof(otherwise));
            ++p->pos;
            if (!expect(p, TOK_LBRACE, "'{' after 'else'", NULL) ||
                !parse_block_body(p, &otherwise)) {
                goto stmt_error;
            }
            out->else_body = otherwise.body;
            out->else_count = otherwise.body_count;
        }
        return 1;
    }

    if (token->kind == TOK_LBRACE) {
        out->kind = STMT_BLOCK;
        ++p->pos;
        if (!parse_block_body(p, out)) {
            goto stmt_error;
        }
        return 1;
    }

    if (token->kind == TOK_AT) {
        const Token *name;
        ++p->pos;
        if (!expect(p, TOK_IDENT, "'high' or 'low' after '@'", &name)) {
            goto stmt_error;
        }
        if (strcmp(name->text, "high") == 0) {
            out->kind = STMT_HIGH;
        } else if (strcmp(name->text, "low") == 0) {
            out->kind = STMT_LOW;
        } else {
            set_error(p, "line %d: unknown attribute '@%s'", name->line, name->text);
            goto stmt_error;
        }
        if (!expect(p, TOK_LBRACE, "'{'", NULL) || !parse_block_body(p, out)) {
            goto stmt_error;
        }
        return 1;
    }

    if (token->kind == TOK_ARENA) {
        const Token *size;
        ++p->pos;
        if (!expect(p, TOK_INT, "arena size", &size)) {
            return 0;
        }
        out->kind = STMT_ARENA;
        out->capacity = size->int_value;
        if (!expect(p, TOK_LBRACE, "'{'", NULL) || !parse_block_body(p, out)) {
            goto stmt_error;
        }
        return 1;
    }

    if (token->kind == TOK_SESSION) {
        const Token *size;
        ++p->pos;
        if (!expect(p, TOK_INT, "session size", &size)) {
            return 0;
        }
        out->kind = STMT_SESSION;
        out->capacity = size->int_value;
        if (!expect(p, TOK_LBRACE, "'{'", NULL) || !parse_block_body(p, out)) {
            goto stmt_error;
        }
        return 1;
    }

    if (token->kind == TOK_OPBIN) {
        long long code = 0;
        ++p->pos;
        if (peek(p)->kind == TOK_IDENT) {
            name = peek(p);
            if (!opcode_for(name->text, &code)) {
                set_error(p, "line %d: unknown opcode '%s'", name->line, name->text);
                return 0;
            }
            ++p->pos;
        } else if (peek(p)->kind == TOK_INT) {
            code = peek(p)->int_value;
            ++p->pos;
        } else {
            set_error(p, "line %d: expected opcode name or byte", token->line);
            return 0;
        }
        out->kind = STMT_RAW;
        {
            Expr byte;
            memset(&byte, 0, sizeof(byte));
            byte.kind = EXPR_INT;
            byte.int_value = code;
            ast_add_byte(out, byte);
        }
        if (!expect(p, TOK_SEMI, "';'", NULL)) {
            goto stmt_error;
        }
        return 1;
    }

    if (token->kind == TOK_ASM) {
        ++p->pos;
        out->kind = STMT_ASM;
        if (!expect(p, TOK_LBRACE, "'{'", NULL)) {
            return 0;
        }
        while (peek(p)->kind == TOK_STR) {
            const Token *line = peek(p);
            ast_add_asm_line(out, ess_strndup((const char *)line->str, line->str_len));
            ++p->pos;
            if (peek(p)->kind == TOK_COMMA) {
                ++p->pos;
            }
        }
        if (!expect(p, TOK_RBRACE, "'}'", NULL)) {
            goto stmt_error;
        }
        if (peek(p)->kind == TOK_SEMI) {
            ++p->pos;
        }
        return 1;
    }

    if (token->kind == TOK_IDENT && strcmp(token->text, "raw") == 0) {
        ++p->pos;
        out->kind = STMT_RAW;
        if (!expect(p, TOK_LBRACE, "'{'", NULL)) {
            return 0;
        }
        while (peek(p)->kind != TOK_RBRACE) {
            if (peek(p)->kind != TOK_INT) {
                set_error(p, "line %d: expected byte literal", peek(p)->line);
                goto stmt_error;
            }
            {
                Expr byte;
                memset(&byte, 0, sizeof(byte));
                byte.kind = EXPR_INT;
                byte.int_value = peek(p)->int_value;
                byte.line = peek(p)->line;
                ast_add_byte(out, byte);
            }
            ++p->pos;
            if (peek(p)->kind == TOK_COMMA) {
                ++p->pos;
            }
        }
        ++p->pos; /* '}' */
        if (peek(p)->kind == TOK_SEMI) {
            ++p->pos;
        }
        return 1;
    }

    if (token->kind == TOK_IDENT) {
        out->name = ess_strndup(token->text, strlen(token->text));
        ++p->pos;
        if (peek(p)->kind == TOK_DOT) {
            const Token *member;
            ++p->pos;
            if (!expect(p, TOK_IDENT, "field or method name after '.'", &member)) {
                goto stmt_error;
            }
            if (strcmp(member->text, "push") == 0 &&
                peek(p)->kind == TOK_LPAREN) {
                out->kind = STMT_VEC_PUSH;
                if (!expect(p, TOK_LPAREN, "'(' after '.push'", NULL) ||
                    !parse_expr(p, &out->value) ||
                    !expect(p, TOK_RPAREN, "')'", NULL) ||
                    !expect(p, TOK_SEMI, "';'", NULL)) {
                    goto stmt_error;
                }
                return 1;
            }
            out->kind = STMT_ASSIGN;
            out->field = ess_strndup(member->text, strlen(member->text));
            if (!expect(p, TOK_EQ, "'='", NULL) ||
                !parse_expr(p, &out->value) ||
                !expect(p, TOK_SEMI, "';'", NULL)) {
                goto stmt_error;
            }
            return 1;
        }
        if (peek(p)->kind == TOK_LPAREN) {
            out->kind = STMT_CALL;
            ++p->pos;
            if (peek(p)->kind != TOK_RPAREN) {
                for (;;) {
                    if (!parse_expr(p, &arg)) {
                        goto stmt_error;
                    }
                    ast_add_arg(out, arg);
                    if (peek(p)->kind != TOK_COMMA) {
                        break;
                    }
                    ++p->pos;
                }
            }
            if (!expect(p, TOK_RPAREN, "')'", NULL) ||
                !expect(p, TOK_SEMI, "';'", NULL)) {
                goto stmt_error;
            }
            return 1;
        }
        if (peek(p)->kind == TOK_LBRACKET) {
            out->kind = STMT_INDEX_SET;
            ++p->pos;
            if (!parse_expr(p, &out->index) ||
                !expect(p, TOK_RBRACKET, "']'", NULL)) {
                goto stmt_error;
            }
            if (peek(p)->kind == TOK_DOT) {
                const Token *field_name;
                ++p->pos;
                if (!expect(p, TOK_IDENT, "field name after '.'", &field_name)) {
                    goto stmt_error;
                }
                out->field = ess_strndup(field_name->text,
                                         strlen(field_name->text));
            }
            if (!expect(p, TOK_EQ, "'='", NULL) ||
                !parse_expr(p, &out->value) ||
                !expect(p, TOK_SEMI, "';'", NULL)) {
                goto stmt_error;
            }
            return 1;
        }
        if (peek(p)->kind == TOK_EQ) {
            out->kind = STMT_ASSIGN;
            ++p->pos;
            if (!parse_expr(p, &out->value) || !expect(p, TOK_SEMI, "';'", NULL)) {
                goto stmt_error;
            }
            return 1;
        }
        set_error(p, "line %d: expected '(' or '[' after '%s'", token->line, token->text);
        goto stmt_error;
    }

    set_error(p, "line %d: expected statement", token->line);
    return 0;

stmt_error:
    free_stmt_content(out);
    return 0;
}

static int parse_function(Parser *p, int mode, int is_extern)
{
    Function function;
    const Token *name;
    size_t i;
    size_t const_base = p->const_count;

    memset(&function, 0, sizeof(function));
    function.mode = mode;
    function.is_extern = is_extern;
    ++p->pos; /* 'fn' */
    if (!expect(p, TOK_IDENT, "function name", &name)) {
        return 0;
    }
    function.name = ess_strndup(name->text, strlen(name->text));
    function.line = name->line;
    if (!expect(p, TOK_LPAREN, "'('", NULL)) {
        goto function_error;
    }
    while (peek(p)->kind != TOK_RPAREN) {
        Param param;
        const Token *param_name;
        TypeSpec spec;
        memset(&param, 0, sizeof(param));
        if (!expect(p, TOK_IDENT, "parameter name", &param_name)) {
            goto function_error;
        }
        param.name = ess_strndup(param_name->text, strlen(param_name->text));
        if (!expect(p, TOK_COLON, "':' after parameter name", NULL) ||
            !parse_type_spec(p, &spec)) {
            free(param.name);
            goto function_error;
        }
        param.type = spec.type;
        param.width = spec.width;
        param.endian = spec.endian;
        param.struct_name = spec.struct_name;
        param.array_count = spec.array_count;
        ast_add_param(&function, param);
        if (peek(p)->kind == TOK_COMMA) {
            ++p->pos;
            continue;
        }
        break;
    }
    if (!expect(p, TOK_RPAREN, "')' after parameters", NULL)) {
        goto function_error;
    }
    /* A missing "-> type" declares a procedure; it still returns u64 0. */
    function.return_type = TYPE_U64;
    function.return_width = 64;
    function.return_endian = ENDIAN_DEFAULT;
    if (peek(p)->kind == TOK_ARROW) {
        TypeSpec spec;
        ++p->pos;
        if (!parse_type_spec(p, &spec)) {
            goto function_error;
        }
        function.return_type = spec.type;
        function.return_width = spec.width;
        function.return_endian = spec.endian;
        function.return_struct_name = spec.struct_name;
        function.return_array_count = spec.array_count;
    }
    if (function.return_type == TYPE_INVALID) {
        goto function_error;
    }
    if (is_extern) {
        if (!expect(p, TOK_SEMI, "';' after extern declaration", NULL)) {
            goto function_error;
        }
        ast_add_function(p->program, function);
        return 1;
    }
    if (!expect(p, TOK_LBRACE, "'{'", NULL)) {
        goto function_error;
    }
    while (peek(p)->kind != TOK_RBRACE) {
        Stmt stmt;
        if (peek(p)->kind == TOK_EOF) {
            set_error(p, "line %d: expected '}'", peek(p)->line);
            goto function_error;
        }
        if (!parse_stmt(p, &stmt)) {
            goto function_error;
        }
        ast_add_stmt(&function, stmt);
    }
    ++p->pos;
    p->const_count = const_base;
    ast_add_function(p->program, function);
    return 1;

function_error:
    for (i = 0; i < function.param_count; ++i) {
        free(function.params[i].name);
        free(function.params[i].struct_name);
    }
    free(function.params);
    free(function.return_struct_name);
    for (i = 0; i < function.body_count; ++i) {
        free_stmt_content(&function.body[i]);
    }
    free(function.body);
    free(function.name);
    return 0;
}

static int parse_bitstruct(Parser *p, int endian)
{
    BitStruct layout;
    const Token *name;

    memset(&layout, 0, sizeof(layout));
    layout.endian = endian;
    ++p->pos; /* 'bitstruct' */
    if (!expect(p, TOK_IDENT, "bitstruct name", &name)) {
        return 0;
    }
    layout.name = ess_strndup(name->text, strlen(name->text));
    if (!expect(p, TOK_LBRACE, "'{'", NULL)) {
        free(layout.name);
        return 0;
    }
    while (peek(p)->kind != TOK_RBRACE) {
        BitField field;
        const Token *field_name;
        memset(&field, 0, sizeof(field));
        if (peek(p)->kind == TOK_EOF || !expect(p, TOK_IDENT, "field name", &field_name) ||
            !expect(p, TOK_COLON, "':'", NULL)) {
            goto field_error;
        }
        field.name = ess_strndup(field_name->text, strlen(field_name->text));
        if (strcmp(field_name->text, "pad") == 0) {
            const Token *size;
            if (!expect(p, TOK_INT, "padding width", &size) ||
                !expect(p, TOK_SEMI, "';'", NULL)) {
                free(field.name);
                goto field_error;
            }
            field.is_pad = 1;
            field.width = (int)size->int_value;
        } else {
            TypeSpec spec;
            if (!parse_type_spec(p, &spec) ||
                !expect(p, TOK_SEMI, "';'", NULL)) {
                free(field.name);
                goto field_error;
            }
            if (spec.type == TYPE_STR || spec.type == TYPE_VEC ||
                spec.type == TYPE_STRUCT || spec.array_count != 0) {
                set_error(p, "line %d: bitstruct fields must be scalar types",
                          field_name->line);
                free(spec.struct_name);
                free(field.name);
                goto field_error;
            }
            field.width = spec.width;
            free(spec.struct_name);
        }
        if (field.width < 1 || field.width > 64) {
            set_error(p, "line %d: width must be 1..64", field_name->line);
            goto field_error;
        }
        ast_add_field(&layout, field);
        continue;

field_error:
        {
            size_t i;
            for (i = 0; i < layout.field_count; ++i) {
                free(layout.fields[i].name);
            }
            free(layout.fields);
            free(layout.name);
            return 0;
        }
    }
    ++p->pos;
    ast_add_bitstruct(p->program, layout);
    return 1;
}

static int parse_endian_attribute(Parser *p, int *out_endian)
{
    const Token *name;

    ++p->pos; /* '@' */
    if (!expect(p, TOK_IDENT, "'endian' after '@'", &name)) {
        return 0;
    }
    if (strcmp(name->text, "endian") != 0) {
        set_error(p, "line %d: unknown attribute '@%s'", name->line, name->text);
        return 0;
    }
    if (!expect(p, TOK_LPAREN, "'(' after '@endian'", NULL) ||
        !expect(p, TOK_IDENT, "'big' or 'little'", &name)) {
        return 0;
    }
    if (strcmp(name->text, "big") == 0) {
        *out_endian = ENDIAN_BIG;
    } else if (strcmp(name->text, "little") == 0) {
        *out_endian = ENDIAN_LITTLE;
    } else {
        set_error(p, "line %d: expected 'big' or 'little', found '%s'",
                  name->line, name->text);
        return 0;
    }
    return expect(p, TOK_RPAREN, "')' after @endian", NULL);
}


static int parse_struct(Parser *p)
{
    StructDef def;
    const Token *name;

    memset(&def, 0, sizeof(def));
    ++p->pos; /* 'struct' */
    if (!expect(p, TOK_IDENT, "struct name", &name)) {
        return 0;
    }
    def.name = ess_strndup(name->text, strlen(name->text));
    if (!expect(p, TOK_LBRACE, "'{'", NULL)) {
        free(def.name);
        return 0;
    }
    while (peek(p)->kind != TOK_RBRACE) {
        StructField field;
        TypeSpec spec;
        const Token *field_name;

        memset(&field, 0, sizeof(field));
        if (peek(p)->kind == TOK_EOF ||
            !expect(p, TOK_IDENT, "field name", &field_name) ||
            !expect(p, TOK_COLON, "':'", NULL)) {
            goto struct_error;
        }
        field.name = ess_strndup(field_name->text, strlen(field_name->text));
        if (!parse_type_spec(p, &spec)) {
            free(field.name);
            goto struct_error;
        }
        field.type = spec.type;
        field.width = spec.width;
        field.endian = spec.endian;
        field.elem_type = spec.elem_type;
        field.elem_width = spec.elem_width;
        field.struct_name = spec.struct_name;
        field.array_count = spec.array_count;
        if (peek(p)->kind == TOK_COMMA || peek(p)->kind == TOK_SEMI) {
            ++p->pos;
        }
        def.fields = (StructField *)ess_realloc(
            def.fields, (def.field_count + 1) * sizeof(*def.fields));
        def.fields[def.field_count++] = field;
    }
    ++p->pos; /* '}' */
    ast_add_struct(p->program, def);
    return 1;

struct_error:
    {
        size_t i;
        for (i = 0; i < def.field_count; ++i) {
            free(def.fields[i].name);
            free(def.fields[i].struct_name);
        }
        free(def.fields);
        free(def.name);
    }
    return 0;
}

static int parse_const(Parser *p)
{
    const Token *name;
    TypeSpec spec;
    Expr value;
    long long constant;

    ++p->pos; /* 'const' */
    if (!expect(p, TOK_IDENT, "constant name", &name) ||
        !expect(p, TOK_COLON, "':'", NULL) ||
        !parse_type_spec(p, &spec)) {
        return 0;
    }
    if (spec.type == TYPE_STRUCT || spec.type == TYPE_STR ||
        spec.type == TYPE_VEC || spec.array_count != 0) {
        set_error(p, "line %d: constants must be scalar integers", name->line);
        free(spec.struct_name);
        return 0;
    }
    free(spec.struct_name);
    if (!expect(p, TOK_EQ, "'='", NULL) || !parse_expr(p, &value)) {
        return 0;
    }
    if (!const_eval(p, &value, &constant)) {
        free_expr(&value);
        set_error(p, "line %d: constant initializer is not compile-time",
                  name->line);
        return 0;
    }
    free_expr(&value);
    if (!expect(p, TOK_SEMI, "';'", NULL)) {
        return 0;
    }
    return const_add(p, name->text, constant);
}

static int parse_enum(Parser *p)
{
    const Token *name;
    long long next_value = 0;

    ++p->pos; /* 'enum' */
    if (!expect(p, TOK_IDENT, "enum name", &name) ||
        !expect(p, TOK_LBRACE, "'{'", NULL)) {
        return 0;
    }
    while (peek(p)->kind != TOK_RBRACE) {
        const Token *member;
        char qualified[256];
        if (peek(p)->kind == TOK_EOF ||
            !expect(p, TOK_IDENT, "enumerator name", &member)) {
            return 0;
        }
        if (peek(p)->kind == TOK_EQ) {
            Expr value;
            ++p->pos;
            if (!parse_expr(p, &value)) {
                return 0;
            }
            if (!const_eval(p, &value, &next_value)) {
                free_expr(&value);
                set_error(p, "line %d: enumerator value is not compile-time",
                          member->line);
                return 0;
            }
            free_expr(&value);
        }
        snprintf(qualified, sizeof(qualified), "%s.%s", name->text, member->text);
        if (!const_add(p, qualified, next_value)) {
            return 0;
        }
        next_value = next_value + 1;
        if (peek(p)->kind == TOK_COMMA) {
            ++p->pos;
        }
    }
    ++p->pos; /* '}' */
    if (peek(p)->kind == TOK_SEMI) {
        ++p->pos;
    }
    return 1;
}

static int function_name_taken(const Program *program, const char *name)
{
    size_t i;

    for (i = 0; i < program->function_count; ++i) {
        if (strcmp(program->functions[i].name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

/* test "description" { ... } — a top-level test block. It parses into a
 * normal function flagged is_test so analysis and code generation treat it
 * like any other function; normal builds drop it via ast_strip_tests() and
 * --test wires the blocks into the synthesized runner. */
static int parse_test(Parser *p)
{
    Function function;
    const Token *name_tok;
    const char *saved_test;
    char generated[64];
    int n = 0;
    size_t i;

    memset(&function, 0, sizeof(function));
    function.mode = MODE_LOW;
    function.is_test = 1;
    function.return_type = TYPE_U64;
    function.return_width = 64;
    function.return_endian = ENDIAN_DEFAULT;
    ++p->pos; /* 'test' */
    if (!expect(p, TOK_STR, "test name string after 'test'", &name_tok)) {
        return 0;
    }
    function.line = name_tok->line;
    function.test_name = ess_strndup((const char *)name_tok->str,
                                     name_tok->str_len);
    /* Internal symbol; skip any name the unit already uses. */
    for (;;) {
        snprintf(generated, sizeof(generated), "ess_test_%d", n);
        if (!function_name_taken(p->program, generated)) {
            break;
        }
        ++n;
    }
    function.name = ess_strndup(generated, strlen(generated));
    saved_test = p->current_test;
    if (!expect(p, TOK_LBRACE, "'{'", NULL)) {
        goto test_error;
    }
    p->current_test = function.test_name;
    while (peek(p)->kind != TOK_RBRACE) {
        Stmt stmt;
        if (peek(p)->kind == TOK_EOF) {
            set_error(p, "line %d: expected '}'", peek(p)->line);
            goto test_error;
        }
        if (!parse_stmt(p, &stmt)) {
            goto test_error;
        }
        ast_add_stmt(&function, stmt);
    }
    ++p->pos;
    p->current_test = saved_test;
    ast_add_function(p->program, function);
    return 1;

test_error:
    p->current_test = saved_test;
    free(function.name);
    free(function.test_name);
    for (i = 0; i < function.body_count; ++i) {
        free_stmt_content(&function.body[i]);
    }
    free(function.body);
    return 0;
}

static int parse_unit(Parser *parser)
{
    while (peek(parser)->kind != TOK_EOF) {
        if (peek(parser)->kind == TOK_FN) {
            if (!parse_function(parser, MODE_LOW, 0)) {
                return 0;
            }
        } else if (peek(parser)->kind == TOK_IDENT &&
                   strcmp(peek(parser)->text, "extern") == 0) {
            ++parser->pos;
            if (peek(parser)->kind != TOK_FN) {
                set_error(parser, "line %d: expected 'fn' after 'extern'",
                          peek(parser)->line);
                return 0;
            }
            if (!parse_function(parser, MODE_LOW, 1)) {
                return 0;
            }
        } else if (peek(parser)->kind == TOK_IDENT &&
                   strcmp(peek(parser)->text, "use") == 0) {
            if (!parse_use(parser)) {
                return 0;
            }
        } else if (peek(parser)->kind == TOK_AT) {
            const Token *attr;
            if (parser->pos + 1 < parser->count &&
                peek(parser)->kind == TOK_AT) {
                attr = &parser->tokens[parser->pos + 1];
            } else {
                attr = NULL;
            }
            if (attr != NULL && attr->kind == TOK_IDENT &&
                (strcmp(attr->text, "high") == 0 ||
                 strcmp(attr->text, "low") == 0)) {
                int mode = strcmp(attr->text, "high") == 0 ? MODE_HIGH : MODE_LOW;
                parser->pos += 2; /* '@' + mode name */
                if (peek(parser)->kind != TOK_FN) {
                    set_error(parser, "line %d: expected 'fn' after '@high'/'@low'",
                              peek(parser)->line);
                    return 0;
                }
                if (!parse_function(parser, mode, 0)) {
                    return 0;
                }
            } else {
                int endian = ENDIAN_DEFAULT;
                if (!parse_endian_attribute(parser, &endian)) {
                    return 0;
                }
                if (peek(parser)->kind != TOK_IDENT ||
                    strcmp(peek(parser)->text, "bitstruct") != 0) {
                    set_error(parser, "line %d: @endian must precede a bitstruct",
                              peek(parser)->line);
                    return 0;
                }
                if (!parse_bitstruct(parser, endian)) {
                    return 0;
                }
            }
        } else if (peek(parser)->kind == TOK_IDENT &&
                   strcmp(peek(parser)->text, "bitstruct") == 0) {
            if (!parse_bitstruct(parser, ENDIAN_DEFAULT)) {
                return 0;
            }
        } else if (peek(parser)->kind == TOK_IDENT &&
                   strcmp(peek(parser)->text, "struct") == 0) {
            if (!parse_struct(parser)) {
                return 0;
            }
        } else if (peek(parser)->kind == TOK_IDENT &&
                   strcmp(peek(parser)->text, "const") == 0) {
            if (!parse_const(parser)) {
                return 0;
            }
        } else if (peek(parser)->kind == TOK_IDENT &&
                   strcmp(peek(parser)->text, "enum") == 0) {
            if (!parse_enum(parser)) {
                return 0;
            }
        } else if (peek(parser)->kind == TOK_TEST) {
            if (!parse_test(parser)) {
                return 0;
            }
        } else {
            set_error(parser, "line %d: expected 'fn', 'test', 'bitstruct' or 'use'", peek(parser)->line);
            return 0;
        }
    }
    return 1;
}

/* Appends `name();` — a call to a zero-argument function. */
static void add_call_stmt(Function *function, const char *name, int line)
{
    Stmt call;

    memset(&call, 0, sizeof(call));
    call.kind = STMT_CALL;
    call.line = line;
    call.name = ess_strndup(name, strlen(name));
    ast_add_stmt(function, call);
}

/* Appends `sys_write(1, text, length);`. */
static void add_write_stmt(Function *function, Program *program,
                           const char *text, size_t length, int line)
{
    Stmt write;
    size_t i;

    memset(&write, 0, sizeof(write));
    write.kind = STMT_CALL;
    write.line = line;
    write.name = ess_strndup("sys_write", 9);
    write.arg_count = 3;
    write.args = (Expr *)ess_malloc(3 * sizeof(*write.args));
    memset(write.args, 0, 3 * sizeof(*write.args));
    write.args[0].kind = EXPR_INT;
    write.args[0].int_value = 1; /* stdout */
    write.args[1].kind = EXPR_STRING;
    write.args[1].string_index = ast_add_string(program,
                                                (const unsigned char *)text,
                                                length);
    write.args[1].string_length = length;
    write.args[2].kind = EXPR_INT;
    write.args[2].int_value = (long long)length;
    for (i = 0; i < 3; ++i) {
        write.args[i].line = line;
        write.args[i].arena_id = -1;
    }
    ast_add_stmt(function, write);
}

/* Builds the synthetic `main` for `essc --test`: every test block runs in
 * declaration order, each followed by "[PASS] <name>", then a "<N> passed"
 * summary. Returns without touching the program when there are no test
 * blocks. A user main() is dropped — the runner replaces it, so `--test`
 * executes only the test blocks. */
void parser_build_test_runner(Program *program)
{
    Function runner;
    size_t test_count = 0;
    size_t i;
    size_t kept = 0;
    char summary[64];

    for (i = 0; i < program->function_count; ++i) {
        if (program->functions[i].is_test) {
            ++test_count;
        }
    }
    if (test_count == 0) {
        return;
    }

    for (i = 0; i < program->function_count; ++i) {
        if (strcmp(program->functions[i].name, "main") == 0) {
            ast_free_function(&program->functions[i]);
            continue;
        }
        if (kept != i) {
            program->functions[kept] = program->functions[i];
        }
        ++kept;
    }
    program->function_count = kept;

    memset(&runner, 0, sizeof(runner));
    runner.name = ess_strndup("main", 4);
    runner.line = 1;
    runner.mode = MODE_LOW;
    runner.return_type = TYPE_U64;
    runner.return_width = 64;
    runner.return_endian = ENDIAN_DEFAULT;

    for (i = 0; i < program->function_count; ++i) {
        const Function *test = &program->functions[i];
        char *pass;
        size_t pass_len;

        if (!test->is_test) {
            continue;
        }
        add_call_stmt(&runner, test->name, test->line);
        pass_len = strlen(test->test_name) + 16;
        pass = (char *)ess_malloc(pass_len);
        snprintf(pass, pass_len, "[PASS] %s\n", test->test_name);
        add_write_stmt(&runner, program, pass, strlen(pass), test->line);
        free(pass);
    }

    snprintf(summary, sizeof(summary), "%zu passed\n", test_count);
    add_write_stmt(&runner, program, summary, strlen(summary), runner.line);

    ast_add_function(program, runner);
}

int parser_parse_file(const Token *tokens, size_t count,
                      const char *source_path, Program **out_program,
                      char *err, size_t err_size)
{
    Parser parser;
    IncludeState includes;
    char *root_norm = NULL;
    size_t i;

    memset(&parser, 0, sizeof(parser));
    memset(&includes, 0, sizeof(includes));
    if (source_path != NULL) {
        root_norm = normalize_path(source_path);
        includes.active[includes.active_count++] = root_norm;
    }
    parser.tokens = tokens;
    parser.count = count;
    parser.source_path = source_path;
    parser.includes = &includes;
    parser.program = ast_new_program();

    if (!parse_unit(&parser)) {
        goto error;
    }
    if (parser.program->function_count == 0) {
        set_error(&parser, "line 1: no 'main' function");
        goto error;
    }

    for (i = 0; i < includes.done_count; ++i) {
        free(includes.done[i]);
    }
    free(root_norm);
    const_free_table(&parser);
    *out_program = parser.program;
    return 1;

error:
    if (err_size > 0) {
        snprintf(err, err_size, "%s", parser.error);
    }
    for (i = 0; i < includes.done_count; ++i) {
        free(includes.done[i]);
    }
    free(root_norm);
    const_free_table(&parser);
    ast_free_program(parser.program);
    return 0;
}

int parser_parse(const Token *tokens, size_t count, Program **out_program,
                 char *err, size_t err_size)
{
    return parser_parse_file(tokens, count, NULL, out_program, err, err_size);
}
