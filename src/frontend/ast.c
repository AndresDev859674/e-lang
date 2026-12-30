#include "ast.h"

#include "common.h"

#include <stdlib.h>
#include <string.h>

Program *ast_new_program(void)
{
    Program *program = (Program *)ess_malloc(sizeof(*program));
    memset(program, 0, sizeof(*program));
    program->default_endian = ENDIAN_LITTLE;
    return program;
}

size_t ast_add_string(Program *program, const unsigned char *bytes, size_t length)
{
    char *copy = (char *)ess_malloc(length + 1);
    memcpy(copy, bytes, length);
    copy[length] = '\0';

    program->strings = (StringLiteral *)ess_realloc(
        program->strings, (program->string_count + 1) * sizeof(*program->strings));
    program->strings[program->string_count].bytes = copy;
    program->strings[program->string_count].length = length;
    return program->string_count++;
}

void ast_add_function(Program *program, Function function)
{
    program->functions = (Function *)ess_realloc(
        program->functions, (program->function_count + 1) * sizeof(*program->functions));
    program->functions[program->function_count++] = function;
}

void ast_add_param(Function *function, Param param)
{
    function->params = (Param *)ess_realloc(
        function->params, (function->param_count + 1) * sizeof(*function->params));
    function->params[function->param_count++] = param;
}

void ast_add_bitstruct(Program *program, BitStruct layout)
{
    program->bitstructs = (BitStruct *)ess_realloc(
        program->bitstructs, (program->bitstruct_count + 1) * sizeof(*program->bitstructs));
    program->bitstructs[program->bitstruct_count++] = layout;
}

const BitStruct *ast_find_bitstruct(const Program *program, const char *name)
{
    size_t i;
    for (i = 0; i < program->bitstruct_count; ++i) {
        if (strcmp(program->bitstructs[i].name, name) == 0) {
            return &program->bitstructs[i];
        }
    }
    return NULL;
}

void ast_add_struct(Program *program, StructDef layout)
{
    program->structs = (StructDef *)ess_realloc(
        program->structs, (program->struct_count + 1) * sizeof(*program->structs));
    program->structs[program->struct_count++] = layout;
}

StructDef *ast_find_struct(Program *program, const char *name)
{
    size_t i;
    for (i = 0; i < program->struct_count; ++i) {
        if (strcmp(program->structs[i].name, name) == 0) {
            return &program->structs[i];
        }
    }
    return NULL;
}

const StructDef *ast_find_struct_const(const Program *program, const char *name)
{
    size_t i;
    for (i = 0; i < program->struct_count; ++i) {
        if (strcmp(program->structs[i].name, name) == 0) {
            return &program->structs[i];
        }
    }
    return NULL;
}

void ast_add_field(BitStruct *layout, BitField field)
{
    layout->fields = (BitField *)ess_realloc(
        layout->fields, (layout->field_count + 1) * sizeof(*layout->fields));
    layout->fields[layout->field_count++] = field;
    layout->total_bits += field.width;
}

void ast_add_stmt(Function *function, Stmt stmt)
{
    function->body = (Stmt *)ess_realloc(
        function->body, (function->body_count + 1) * sizeof(*function->body));
    function->body[function->body_count++] = stmt;
}

void ast_add_child_stmt(Stmt *parent, Stmt child)
{
    parent->body = (Stmt *)ess_realloc(
        parent->body, (parent->body_count + 1) * sizeof(*parent->body));
    parent->body[parent->body_count++] = child;
}

void ast_add_arg(Stmt *stmt, Expr arg)
{
    stmt->args = (Expr *)ess_realloc(stmt->args, (stmt->arg_count + 1) * sizeof(*stmt->args));
    stmt->args[stmt->arg_count++] = arg;
}

void ast_add_byte(Stmt *stmt, Expr byte)
{
    stmt->bytes = (Expr *)ess_realloc(stmt->bytes, (stmt->byte_count + 1) * sizeof(*stmt->bytes));
    stmt->bytes[stmt->byte_count++] = byte;
}

void ast_add_asm_line(Stmt *stmt, char *line)
{
    stmt->asm_lines = (char **)ess_realloc(
        stmt->asm_lines, (stmt->asm_count + 1) * sizeof(*stmt->asm_lines));
    stmt->asm_lines[stmt->asm_count++] = line;
}

static void ast_free_expr(Expr *expr)
{
    size_t i;
    if (expr->sub != NULL) {
        ast_free_expr(expr->sub);
        free(expr->sub);
        expr->sub = NULL;
    }
    if (expr->right != NULL) {
        ast_free_expr(expr->right);
        free(expr->right);
        expr->right = NULL;
    }
    for (i = 0; i < expr->item_count; ++i) {
        ast_free_expr(expr->items[i]);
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
        ast_free_expr(expr->args[i]);
        free(expr->args[i]);
    }
    free(expr->args);
    free(expr->field);
    if (expr->kind == EXPR_IDENT || expr->kind == EXPR_INDEX ||
        expr->kind == EXPR_MOVE || expr->kind == EXPR_BITPACK ||
        expr->kind == EXPR_FIELD || expr->kind == EXPR_BUILTIN ||
        expr->kind == EXPR_CALL || expr->kind == EXPR_SIZEOF ||
        expr->kind == EXPR_STRUCT_LIT) {
        free(expr->name);
    }
}

static void ast_free_stmt(Stmt *stmt)
{
    size_t i;
    free(stmt->name);
    free(stmt->reg_name);
    free(stmt->type_name);
    free(stmt->field);
    ast_free_expr(&stmt->value);
    ast_free_expr(&stmt->index);
    ast_free_expr(&stmt->cond);
    for (i = 0; i < stmt->arg_count; ++i) {
        ast_free_expr(&stmt->args[i]);
    }
    free(stmt->args);
    for (i = 0; i < stmt->byte_count; ++i) {
        ast_free_expr(&stmt->bytes[i]);
    }
    free(stmt->bytes);
    for (i = 0; i < stmt->asm_count; ++i) {
        free(stmt->asm_lines[i]);
    }
    free(stmt->asm_lines);
    for (i = 0; i < stmt->body_count; ++i) {
        ast_free_stmt(&stmt->body[i]);
    }
    free(stmt->body);
    for (i = 0; i < stmt->else_count; ++i) {
        ast_free_stmt(&stmt->else_body[i]);
    }
    free(stmt->else_body);
    for (i = 0; i < stmt->case_count; ++i) {
        size_t j;
        for (j = 0; j < stmt->cases[i].body_count; ++j) {
            ast_free_stmt(&stmt->cases[i].body[j]);
        }
        free(stmt->cases[i].body);
    }
    free(stmt->cases);
    free(stmt->inits);
}

void ast_free_function(Function *function)
{
    size_t i;
    free(function->name);
    free(function->test_name);
    free(function->return_struct_name);
    for (i = 0; i < function->param_count; ++i) {
        free(function->params[i].name);
        free(function->params[i].struct_name);
    }
    free(function->params);
    for (i = 0; i < function->body_count; ++i) {
        ast_free_stmt(&function->body[i]);
    }
    free(function->body);
}

void ast_strip_tests(Program *program)
{
    size_t i;
    size_t kept = 0;

    for (i = 0; i < program->function_count; ++i) {
        if (program->functions[i].is_test) {
            ast_free_function(&program->functions[i]);
            continue;
        }
        if (kept != i) {
            program->functions[kept] = program->functions[i];
        }
        ++kept;
    }
    program->function_count = kept;
}

void ast_free_program(Program *program)
{
    size_t i;
    if (program == NULL) {
        return;
    }
    for (i = 0; i < program->function_count; ++i) {
        ast_free_function(&program->functions[i]);
    }
    free(program->functions);
    for (i = 0; i < program->bitstruct_count; ++i) {
        size_t f;
        for (f = 0; f < program->bitstructs[i].field_count; ++f) {
            free(program->bitstructs[i].fields[f].name);
        }
        free(program->bitstructs[i].name);
        free(program->bitstructs[i].fields);
    }
    free(program->bitstructs);
    for (i = 0; i < program->struct_count; ++i) {
        size_t f;
        for (f = 0; f < program->structs[i].field_count; ++f) {
            free(program->structs[i].fields[f].name);
            free(program->structs[i].fields[f].struct_name);
        }
        free(program->structs[i].fields);
        free(program->structs[i].name);
    }
    free(program->structs);
    for (i = 0; i < program->string_count; ++i) {
        free(program->strings[i].bytes);
    }
    free(program->strings);
    free(program);
}
