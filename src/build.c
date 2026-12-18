#include "build.h"

#include "ast.h"
#include "common.h"
#include "lexer.h"
#include "parser.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define ess_chdir _chdir
#define ess_getcwd _getcwd
#define ess_mkdir(path) _mkdir(path)
#else
#include <unistd.h>
#define ess_chdir chdir
#define ess_getcwd getcwd
#define ess_mkdir(path) mkdir(path, 0777)
#endif

#define BUILD_MAX_VARS    1024
#define BUILD_MAX_SCOPES  64
#define BUILD_MAX_DEPTH   64
#define BUILD_MAX_ITEMS   64
#define BUILD_MAX_STEPS   1000000

typedef struct {
    char *name;
    char *source;
} CBuildObject;

typedef struct {
    char *name;
    char *source;
    char *objects[BUILD_MAX_ITEMS];
    size_t object_count;
} CBuildExe;

typedef struct {
    char *name;
    char *object;
} CBuildLib;

typedef enum {
    VAL_INT = 0,
    VAL_STR
} ValueKind;

typedef struct {
    ValueKind kind;
    long long integer;
    char *string;
} Value;

typedef struct {
    char *name;
    Value value;
} Var;

typedef struct {
    const Program *program;
    Var vars[BUILD_MAX_VARS];
    size_t var_count;
    size_t scope_starts[BUILD_MAX_SCOPES];
    size_t depth;
    int call_depth;
    char error[256];

    /* Declarative build manifest collected by the build_* builtins. */
    char *exe_names[BUILD_MAX_ITEMS];
    char *exe_sources[BUILD_MAX_ITEMS];
    size_t exe_count;
    char *target;
    char *out_dir;
    char *options[BUILD_MAX_ITEMS];
    size_t option_count;
    char *commands[BUILD_MAX_ITEMS];
    size_t command_count;

    /* Polyglot manifest: C toolchain, C objects/executables, static
     * libraries, and object files offered to later C executables. */
    char *cc;
    char *c_flags[BUILD_MAX_ITEMS];
    size_t c_flag_count;
    CBuildObject c_objects[BUILD_MAX_ITEMS];
    size_t c_object_count;
    CBuildExe c_exes[BUILD_MAX_ITEMS];
    size_t c_exe_count;
    char *link_objects[BUILD_MAX_ITEMS];
    size_t link_object_count;
    char *link_libs[BUILD_MAX_ITEMS];
    size_t link_lib_count;
    CBuildLib static_libs[BUILD_MAX_ITEMS];
    size_t static_lib_count;
} Build;

static void build_error(Build *b, const char *fmt, ...)
{
    va_list ap;
    if (b->error[0] != '\0') {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(b->error, sizeof(b->error), fmt, ap);
    va_end(ap);
}

static Value value_int(long long value)
{
    Value v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_INT;
    v.integer = value;
    return v;
}

static Value value_str(const char *text)
{
    Value v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_STR;
    v.string = ess_strndup(text != NULL ? text : "", strlen(text != NULL ? text : ""));
    return v;
}

static Value value_str_n(const char *text, size_t length)
{
    Value v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_STR;
    v.string = ess_strndup(text, length);
    return v;
}

static int value_truth(const Value *v)
{
    if (v->kind == VAL_STR) {
        return v->string != NULL && v->string[0] != '\0';
    }
    return v->integer != 0;
}

static long long value_number(const Value *v)
{
    if (v->kind == VAL_STR) {
        return strtoll(v->string, NULL, 10);
    }
    return v->integer;
}

static const char *value_text(const Value *v)
{
    return v->kind == VAL_STR ? v->string : "";
}

static void enter_scope(Build *b)
{
    if (b->depth < BUILD_MAX_SCOPES) {
        b->scope_starts[b->depth] = b->var_count;
    }
    ++b->depth;
}

static void leave_scope(Build *b)
{
    if (b->depth > 0) {
        --b->depth;
        if (b->depth < BUILD_MAX_SCOPES) {
            b->var_count = b->scope_starts[b->depth];
        }
    }
}

static Var *find_var(Build *b, const char *name)
{
    size_t i = b->var_count;
    while (i > 0) {
        --i;
        if (strcmp(b->vars[i].name, name) == 0) {
            return &b->vars[i];
        }
    }
    return NULL;
}

static int declare_var(Build *b, const char *name, Value value, int line)
{
    if (b->var_count >= BUILD_MAX_VARS) {
        build_error(b, "line %d: too many build variables", line);
        return 0;
    }
    b->vars[b->var_count].name = ess_strndup(name, strlen(name));
    b->vars[b->var_count].value = value;
    ++b->var_count;
    return 1;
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

static int eval_expr(Build *b, const Expr *expr, Value *out);
static int exec_block(Build *b, const Stmt *body, size_t count,
                      Value *ret, int *did_return);
static int call_function(Build *b, const Function *fn, Value *args,
                         size_t arg_count, Value *out);
static int run_command(const char *command);

static int is_build_builtin(const char *name)
{
    return strcmp(name, "build_exe") == 0 ||
           strcmp(name, "build_target") == 0 ||
           strcmp(name, "build_out_dir") == 0 ||
           strcmp(name, "build_opt") == 0 ||
           strcmp(name, "build_run") == 0 ||
           strcmp(name, "build_cc") == 0 ||
           strcmp(name, "build_c_flags") == 0 ||
           strcmp(name, "build_c_obj") == 0 ||
           strcmp(name, "build_c_exe") == 0 ||
           strcmp(name, "build_link_obj") == 0 ||
           strcmp(name, "build_static_lib") == 0 ||
           strcmp(name, "build_link_lib") == 0 ||
           strcmp(name, "build_cmd") == 0;
}

static int run_build_builtin(Build *b, const char *name, Value *args,
                             size_t arg_count, int line)
{
    if (strcmp(name, "build_exe") == 0) {
        if (arg_count != 2) {
            build_error(b, "line %d: build_exe needs a name and a source path", line);
            return 0;
        }
        if (b->exe_count >= BUILD_MAX_ITEMS) {
            build_error(b, "line %d: too many executable targets", line);
            return 0;
        }
        b->exe_names[b->exe_count] = ess_strndup(value_text(&args[0]),
                                                strlen(value_text(&args[0])));
        b->exe_sources[b->exe_count] = ess_strndup(value_text(&args[1]),
                                                  strlen(value_text(&args[1])));
        ++b->exe_count;
        return 1;
    }
    if (strcmp(name, "build_target") == 0) {
        if (arg_count != 1) {
            build_error(b, "line %d: build_target needs one target name", line);
            return 0;
        }
        b->target = ess_strndup(value_text(&args[0]), strlen(value_text(&args[0])));
        return 1;
    }
    if (strcmp(name, "build_out_dir") == 0) {
        if (arg_count != 1) {
            build_error(b, "line %d: build_out_dir needs one directory", line);
            return 0;
        }
        b->out_dir = ess_strndup(value_text(&args[0]), strlen(value_text(&args[0])));
        return 1;
    }
    if (strcmp(name, "build_opt") == 0) {
        if (arg_count != 1) {
            build_error(b, "line %d: build_opt needs one compiler flag", line);
            return 0;
        }
        if (b->option_count >= BUILD_MAX_ITEMS) {
            build_error(b, "line %d: too many compiler options", line);
            return 0;
        }
        b->options[b->option_count++] = ess_strndup(value_text(&args[0]),
                                                   strlen(value_text(&args[0])));
        return 1;
    }
    if (strcmp(name, "build_run") == 0) {
        if (arg_count != 1) {
            build_error(b, "line %d: build_run needs one command", line);
            return 0;
        }
        if (b->command_count >= BUILD_MAX_ITEMS) {
            build_error(b, "line %d: too many post-build commands", line);
            return 0;
        }
        b->commands[b->command_count++] = ess_strndup(value_text(&args[0]),
                                                      strlen(value_text(&args[0])));
        return 1;
    }
    if (strcmp(name, "build_cc") == 0) {
        if (arg_count != 1) {
            build_error(b, "line %d: build_cc needs one compiler", line);
            return 0;
        }
        b->cc = ess_strndup(value_text(&args[0]), strlen(value_text(&args[0])));
        return 1;
    }
    if (strcmp(name, "build_c_flags") == 0) {
        if (arg_count != 1) {
            build_error(b, "line %d: build_c_flags needs one flag string", line);
            return 0;
        }
        if (b->c_flag_count >= BUILD_MAX_ITEMS) {
            build_error(b, "line %d: too many C flag strings", line);
            return 0;
        }
        b->c_flags[b->c_flag_count++] = ess_strndup(value_text(&args[0]),
                                                   strlen(value_text(&args[0])));
        return 1;
    }
    if (strcmp(name, "build_c_obj") == 0) {
        if (arg_count != 2) {
            build_error(b, "line %d: build_c_obj needs a name and a C source", line);
            return 0;
        }
        if (b->c_object_count >= BUILD_MAX_ITEMS) {
            build_error(b, "line %d: too many C objects", line);
            return 0;
        }
        b->c_objects[b->c_object_count].name =
            ess_strndup(value_text(&args[0]), strlen(value_text(&args[0])));
        b->c_objects[b->c_object_count].source =
            ess_strndup(value_text(&args[1]), strlen(value_text(&args[1])));
        ++b->c_object_count;
        return 1;
    }
    if (strcmp(name, "build_c_exe") == 0) {
        CBuildExe *target;
        size_t i;
        if (arg_count != 2) {
            build_error(b, "line %d: build_c_exe needs a name and a C source", line);
            return 0;
        }
        if (b->c_exe_count >= BUILD_MAX_ITEMS) {
            build_error(b, "line %d: too many C executables", line);
            return 0;
        }
        target = &b->c_exes[b->c_exe_count++];
        target->name = ess_strndup(value_text(&args[0]),
                                   strlen(value_text(&args[0])));
        target->source = ess_strndup(value_text(&args[1]),
                                     strlen(value_text(&args[1])));
        target->object_count = 0;
        for (i = 0; i < b->link_object_count; ++i) {
            target->objects[target->object_count++] = b->link_objects[i];
        }
        return 1;
    }
    if (strcmp(name, "build_link_obj") == 0) {
        if (arg_count != 1) {
            build_error(b, "line %d: build_link_obj needs one object path", line);
            return 0;
        }
        if (b->link_object_count >= BUILD_MAX_ITEMS) {
            build_error(b, "line %d: too many link objects", line);
            return 0;
        }
        b->link_objects[b->link_object_count++] =
            ess_strndup(value_text(&args[0]), strlen(value_text(&args[0])));
        return 1;
    }
    if (strcmp(name, "build_link_lib") == 0) {
        if (arg_count != 1) {
            build_error(b, "line %d: build_link_lib needs one library name", line);
            return 0;
        }
        if (b->link_lib_count >= BUILD_MAX_ITEMS) {
            build_error(b, "line %d: too many link libraries", line);
            return 0;
        }
        b->link_libs[b->link_lib_count++] =
            ess_strndup(value_text(&args[0]), strlen(value_text(&args[0])));
        return 1;
    }
    if (strcmp(name, "build_static_lib") == 0) {
        if (arg_count != 2) {
            build_error(b, "line %d: build_static_lib needs a name and an object", line);
            return 0;
        }
        if (b->static_lib_count >= BUILD_MAX_ITEMS) {
            build_error(b, "line %d: too many static libraries", line);
            return 0;
        }
        b->static_libs[b->static_lib_count].name =
            ess_strndup(value_text(&args[0]), strlen(value_text(&args[0])));
        b->static_libs[b->static_lib_count].object =
            ess_strndup(value_text(&args[1]), strlen(value_text(&args[1])));
        ++b->static_lib_count;
        return 1;
    }
    if (strcmp(name, "build_cmd") == 0) {
        if (arg_count != 1) {
            build_error(b, "line %d: build_cmd needs one command", line);
            return 0;
        }
        printf("  cmd %s\n", value_text(&args[0]));
        fflush(stdout);
        if (!run_command(value_text(&args[0]))) {
            build_error(b, "line %d: build_cmd failed: %s", line,
                        value_text(&args[0]));
            return 0;
        }
        return 1;
    }
    build_error(b, "line %d: unknown build function '%s'", line, name);
    return 0;
}

static int eval_call_args(Build *b, Expr *const *args, size_t arg_count,
                          Value *values)
{
    size_t i;
    if (arg_count > BUILD_MAX_ITEMS) {
        build_error(b, "too many call arguments");
        return 0;
    }
    for (i = 0; i < arg_count; ++i) {
        if (!eval_expr(b, args[i], &values[i])) {
            return 0;
        }
    }
    return 1;
}

static int eval_expr(Build *b, const Expr *expr, Value *out)
{
    switch (expr->kind) {
    case EXPR_INT:
        *out = value_int(expr->int_value);
        return 1;

    case EXPR_STRING:
        *out = value_str_n(b->program->strings[expr->string_index].bytes,
                           b->program->strings[expr->string_index].length);
        return 1;

    case EXPR_IDENT:
    case EXPR_MOVE: {
        Var *var = find_var(b, expr->name);
        if (var == NULL) {
            build_error(b, "line %d: undeclared '%s' in build script",
                        expr->line, expr->name);
            return 0;
        }
        *out = var->value;
        return 1;
    }

    case EXPR_UNARY: {
        Value operand;
        if (!eval_expr(b, expr->sub, &operand)) {
            return 0;
        }
        if (expr->op == UNOP_NEG) *out = value_int(-value_number(&operand));
        else if (expr->op == UNOP_NOT) *out = value_int(!value_truth(&operand));
        else *out = value_int(~value_number(&operand));
        return 1;
    }

    case EXPR_BINARY: {
        Value left;
        Value right;
        if (!eval_expr(b, expr->sub, &left) ||
            !eval_expr(b, expr->right, &right)) {
            return 0;
        }
        if (expr->op == BINOP_ADD &&
            (left.kind == VAL_STR || right.kind == VAL_STR)) {
            char number[32];
            const char *ls = left.kind == VAL_STR ? left.string : number;
            const char *rs = right.kind == VAL_STR ? right.string : number;
            char *joined;
            if (left.kind != VAL_STR) {
                snprintf(number, sizeof(number), "%lld", left.integer);
                ls = number;
            }
            if (right.kind != VAL_STR) {
                snprintf(number, sizeof(number), "%lld", right.integer);
                rs = number;
            }
            joined = (char *)ess_malloc(strlen(ls) + strlen(rs) + 1);
            strcpy(joined, ls);
            strcat(joined, rs);
            *out = value_str(joined);
            free(joined);
            return 1;
        }
        if ((expr->op == BINOP_EQ || expr->op == BINOP_NE) &&
            (left.kind == VAL_STR || right.kind == VAL_STR)) {
            int equal = strcmp(value_text(&left), value_text(&right)) == 0;
            *out = value_int(expr->op == BINOP_EQ ? equal : !equal);
            return 1;
        }
        {
            long long l = value_number(&left);
            long long r = value_number(&right);
            switch (expr->op) {
            case BINOP_ADD: *out = value_int(l + r); break;
            case BINOP_SUB: *out = value_int(l - r); break;
            case BINOP_MUL: *out = value_int(l * r); break;
            case BINOP_DIV:
                if (r == 0) { build_error(b, "line %d: division by zero", expr->line); return 0; }
                *out = value_int(l / r); break;
            case BINOP_MOD:
                if (r == 0) { build_error(b, "line %d: division by zero", expr->line); return 0; }
                *out = value_int(l % r); break;
            case BINOP_SHL: *out = value_int(l << r); break;
            case BINOP_SHR: *out = value_int(l >> r); break;
            case BINOP_AND: *out = value_int(l & r); break;
            case BINOP_OR:  *out = value_int(l | r); break;
            case BINOP_XOR: *out = value_int(l ^ r); break;
            case BINOP_EQ:  *out = value_int(l == r); break;
            case BINOP_NE:  *out = value_int(l != r); break;
            case BINOP_LT:  *out = value_int(l < r); break;
            case BINOP_LE:  *out = value_int(l <= r); break;
            case BINOP_GT:  *out = value_int(l > r); break;
            case BINOP_GE:  *out = value_int(l >= r); break;
            default:
                build_error(b, "line %d: unsupported operator in build script",
                            expr->line);
                return 0;
            }
        }
        return 1;
    }

    case EXPR_CALL: {
        Value args[BUILD_MAX_ITEMS];
        if (!eval_call_args(b, expr->args, expr->arg_count, args)) {
            return 0;
        }
        if (is_build_builtin(expr->name)) {
            if (!run_build_builtin(b, expr->name, args, expr->arg_count,
                                  expr->line)) {
                return 0;
            }
            *out = value_int(0);
            return 1;
        }
        {
            const Function *fn = find_function(b->program, expr->name);
            if (fn == NULL) {
                build_error(b, "line %d: unknown function '%s' in build script",
                            expr->line, expr->name);
                return 0;
            }
            return call_function(b, fn, args, expr->arg_count, out);
        }
    }

    default:
        build_error(b, "line %d: expression is not supported in build scripts",
                    expr->line);
        return 0;
    }
}

static int exec_stmt(Build *b, const Stmt *stmt, Value *ret, int *did_return)
{
    switch (stmt->kind) {
    case STMT_LET: {
        Value value;
        if (!eval_expr(b, &stmt->value, &value)) {
            return 0;
        }
        return declare_var(b, stmt->name, value, stmt->line);
    }

    case STMT_ASSIGN: {
        Value value;
        Var *var = find_var(b, stmt->name);
        if (var == NULL) {
            build_error(b, "line %d: undeclared '%s' in build script",
                        stmt->line, stmt->name);
            return 0;
        }
        if (!eval_expr(b, &stmt->value, &value)) {
            return 0;
        }
        var->value = value;
        return 1;
    }

    case STMT_CALL: {
        Value args[BUILD_MAX_ITEMS];
        size_t i;
        if (stmt->arg_count > BUILD_MAX_ITEMS) {
            build_error(b, "line %d: too many call arguments", stmt->line);
            return 0;
        }
        for (i = 0; i < stmt->arg_count; ++i) {
            if (!eval_expr(b, &stmt->args[i], &args[i])) {
                return 0;
            }
        }
        if (is_build_builtin(stmt->name)) {
            return run_build_builtin(b, stmt->name, args, stmt->arg_count,
                                     stmt->line);
        }
        {
            const Function *fn = find_function(b->program, stmt->name);
            Value ignored;
            if (fn == NULL) {
                build_error(b, "line %d: unknown function '%s' in build script",
                            stmt->line, stmt->name);
                return 0;
            }
            return call_function(b, fn, args, stmt->arg_count, &ignored);
        }
    }

    case STMT_RET:
        if (!eval_expr(b, &stmt->value, ret)) {
            return 0;
        }
        *did_return = 1;
        return 1;

    case STMT_BLOCK:
    case STMT_HIGH:
    case STMT_LOW:
        enter_scope(b);
        if (!exec_block(b, stmt->body, stmt->body_count, ret, did_return)) {
            leave_scope(b);
            return 0;
        }
        leave_scope(b);
        return 1;

    case STMT_IF: {
        Value cond;
        if (!eval_expr(b, &stmt->cond, &cond)) {
            return 0;
        }
        if (value_truth(&cond)) {
            enter_scope(b);
            if (!exec_block(b, stmt->body, stmt->body_count, ret, did_return)) {
                leave_scope(b);
                return 0;
            }
            leave_scope(b);
        } else if (stmt->else_count > 0) {
            enter_scope(b);
            if (!exec_block(b, stmt->else_body, stmt->else_count, ret,
                            did_return)) {
                leave_scope(b);
                return 0;
            }
            leave_scope(b);
        }
        return 1;
    }

    case STMT_WHILE: {
        long long steps = 0;
        for (;;) {
            Value cond;
            if (!eval_expr(b, &stmt->cond, &cond)) {
                return 0;
            }
            if (!value_truth(&cond)) {
                return 1;
            }
            enter_scope(b);
            if (!exec_block(b, stmt->body, stmt->body_count, ret, did_return)) {
                leave_scope(b);
                return 0;
            }
            leave_scope(b);
            if (*did_return) {
                return 1;
            }
            if (++steps > BUILD_MAX_STEPS) {
                build_error(b, "line %d: build loop did not terminate",
                            stmt->line);
                return 0;
            }
        }
    }

    default:
        build_error(b, "line %d: statement is not supported in build scripts",
                    stmt->line);
        return 0;
    }
}

static int exec_block(Build *b, const Stmt *body, size_t count,
                      Value *ret, int *did_return)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        if (!exec_stmt(b, &body[i], ret, did_return)) {
            return 0;
        }
        if (*did_return) {
            return 1;
        }
    }
    return 1;
}

static int call_function(Build *b, const Function *fn, Value *args,
                         size_t arg_count, Value *out)
{
    Value ret = value_int(0);
    int did_return = 0;
    size_t i;

    if (b->call_depth >= BUILD_MAX_DEPTH) {
        build_error(b, "build function call depth exceeded");
        return 0;
    }
    if (arg_count != fn->param_count) {
        build_error(b, "function '%s' expects %zu argument(s), got %zu",
                    fn->name, fn->param_count, arg_count);
        return 0;
    }
    ++b->call_depth;
    enter_scope(b);
    for (i = 0; i < fn->param_count; ++i) {
        if (!declare_var(b, fn->params[i].name, args[i], fn->line)) {
            leave_scope(b);
            --b->call_depth;
            return 0;
        }
    }
    if (!exec_block(b, fn->body, fn->body_count, &ret, &did_return)) {
        leave_scope(b);
        --b->call_depth;
        return 0;
    }
    leave_scope(b);
    --b->call_depth;
    *out = ret;
    return 1;
}

/* ---------------- manifest execution ---------------- */

static char *path_dirname(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    const char *last = slash;
    if (backslash != NULL && (last == NULL || backslash > last)) {
        last = backslash;
    }
    if (last == NULL) {
        return ess_strndup(".", 1);
    }
    if (last == path) {
        return ess_strndup("/", 1);
    }
    return ess_strndup(path, (size_t)(last - path));
}

static char *path_join(const char *dir, const char *name)
{
    size_t dir_len = strlen(dir);
    size_t name_len = strlen(name);
    int need_sep = dir_len > 0 && dir[dir_len - 1] != '/' && dir[dir_len - 1] != '\\';
    char *joined = (char *)ess_malloc(dir_len + (size_t)(need_sep ? 1 : 0) + name_len + 1);
    memcpy(joined, dir, dir_len);
    if (need_sep) {
        joined[dir_len] = '/';
    }
    memcpy(joined + dir_len + (size_t)(need_sep ? 1 : 0), name, name_len + 1);
    return joined;
}

static int mkdir_p(const char *path)
{
    char *copy = ess_strndup(path, strlen(path));
    char *p;
    int ok = 1;

    for (p = copy + 1; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            char saved = *p;
            *p = '\0';
            if (ess_mkdir(copy) != 0 && errno != EEXIST) {
                ok = 0;
            }
            *p = saved;
        }
    }
    if (ok && ess_mkdir(copy) != 0 && errno != EEXIST) {
        ok = 0;
    }
    free(copy);
    return ok;
}

static char *quote_arg(const char *arg)
{
#ifdef _WIN32
    size_t len = strlen(arg);
    char *out = (char *)ess_malloc(len + 3);
    snprintf(out, len + 3, "\"%s\"", arg);
    return out;
#else
    size_t len = strlen(arg);
    size_t extra = 2;
    size_t i;
    char *out;
    char *w;
    for (i = 0; i < len; ++i) {
        if (arg[i] == '\'') {
            extra += 3; /* '\'' */
        }
    }
    out = (char *)ess_malloc(len + extra + 1);
    w = out;
    *w++ = '\'';
    for (i = 0; i < len; ++i) {
        if (arg[i] == '\'') {
            memcpy(w, "'\\''", 4);
            w += 4;
        } else {
            *w++ = arg[i];
        }
    }
    *w++ = '\'';
    *w = '\0';
    return out;
#endif
}

static int run_command(const char *command)
{
    int status = system(command);
    return status == 0;
}

/* Growable command buffer. vsnprintf is retried only after reserving the
 * exact space it reported, so every append is bounded and checked. */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

static void sb_init(StrBuf *sb)
{
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static void sb_free(StrBuf *sb)
{
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static int sb_reserve(StrBuf *sb, size_t extra)
{
    size_t need;
    size_t cap;
    if (extra > (size_t)-1 - sb->len - 1) {
        return 0;
    }
    need = sb->len + extra + 1;
    if (need <= sb->cap) {
        return 1;
    }
    cap = sb->cap != 0 ? sb->cap : 128;
    while (cap < need) {
        if (cap > (size_t)-1 / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }
    sb->data = (char *)ess_realloc(sb->data, cap);
    sb->cap = cap;
    return 1;
}

static int sb_append(StrBuf *sb, const char *text)
{
    size_t n = strlen(text);
    if (!sb_reserve(sb, n)) {
        return 0;
    }
    memcpy(sb->data + sb->len, text, n + 1);
    sb->len += n;
    return 1;
}

static int sb_append_quoted(StrBuf *sb, const char *text)
{
    char *quoted = quote_arg(text);
    int ok = sb_append(sb, quoted);
    free(quoted);
    return ok;
}

static const char *build_cc_name(const Build *b)
{
    if (b->cc != NULL) {
        return b->cc;
    }
#ifdef _WIN32
    return "gcc";
#else
    return "cc";
#endif
}

static const char *object_extension(const Build *b)
{
#ifdef _WIN32
    if (b->target == NULL) {
        return ".obj";
    }
#endif
    if (b->target != NULL && strncmp(b->target, "win", 3) == 0) {
        return ".obj";
    }
    return ".o";
}

static int path_mtime(const char *path, long long *out)
{
    struct stat st;
    if (stat(path, &st) != 0) {
        return 0;
    }
    *out = (long long)st.st_mtime;
    return 1;
}

static int output_is_newer(const char *output, const char *input)
{
    long long out_time;
    long long in_time;
    if (!path_mtime(output, &out_time) || !path_mtime(input, &in_time)) {
        return 0;
    }
    return out_time >= in_time;
}

static int outputs_are_newer(const char *output, const char *input,
                             char *const *extra, size_t extra_count)
{
    size_t i;
    if (!output_is_newer(output, input)) {
        return 0;
    }
    for (i = 0; i < extra_count; ++i) {
        if (!output_is_newer(output, extra[i])) {
            return 0;
        }
    }
    return 1;
}

static char *object_output_path(const char *out_dir, const char *name,
                                const char *extension)
{
    char *base = path_join(out_dir, name);
    size_t base_len = strlen(base);
    size_t ext_len = strlen(extension);
    char *output = (char *)ess_malloc(base_len + ext_len + 1);
    memcpy(output, base, base_len);
    memcpy(output + base_len, extension, ext_len + 1);
    free(base);
    return output;
}

static int append_flag_strings(const Build *b, StrBuf *command)
{
    size_t i;
    for (i = 0; i < b->c_flag_count; ++i) {
        if (!sb_append(command, " ") || !sb_append(command, b->c_flags[i])) {
            return 0;
        }
    }
    return 1;
}

static int run_c_object(Build *b, const char *out_dir, CBuildObject *obj)
{
    const char *extension = object_extension(b);
    char *output = object_output_path(out_dir, obj->name, extension);
    StrBuf command;
    int ok;

    if (output_is_newer(output, obj->source)) {
        printf("up-to-date %s\n", obj->name);
        free(output);
        return 1;
    }

    sb_init(&command);
    ok = sb_append(&command, build_cc_name(b)) &&
         append_flag_strings(b, &command) &&
         sb_append(&command, " -c ") &&
         sb_append_quoted(&command, obj->source) &&
         sb_append(&command, " -o ") &&
         sb_append_quoted(&command, output);
    if (!ok) {
        fprintf(stderr, "essc build: cannot prepare the C compile command\n");
        sb_free(&command);
        free(output);
        return 0;
    }
    printf("  cc %s\n", obj->name);
    fflush(stdout);
    if (!run_command(command.data)) {
        fprintf(stderr, "essc build: C compilation failed for '%s'\n", obj->source);
        sb_free(&command);
        free(output);
        return 0;
    }
    sb_free(&command);
    free(output);
    return 1;
}

static int run_static_lib(const char *out_dir, CBuildLib *lib)
{
    size_t name_len = strlen(lib->name);
    char *file_name = (char *)ess_malloc(name_len + 7);
    char *archive;
    StrBuf command;
    int ok;

    memcpy(file_name, "lib", 3);
    memcpy(file_name + 3, lib->name, name_len);
    memcpy(file_name + 3 + name_len, ".a", 3);
    archive = path_join(out_dir, file_name);
    free(file_name);

    if (output_is_newer(archive, lib->object)) {
        printf("up-to-date %s\n", lib->name);
        free(archive);
        return 1;
    }

    sb_init(&command);
    ok = sb_append(&command, "ar rcs ") &&
         sb_append_quoted(&command, archive) &&
         sb_append(&command, " ") &&
         sb_append_quoted(&command, lib->object);
    if (!ok) {
        fprintf(stderr, "essc build: cannot prepare the archive command\n");
        sb_free(&command);
        free(archive);
        return 0;
    }
    printf("  ar %s\n", lib->name);
    fflush(stdout);
    if (!run_command(command.data)) {
        fprintf(stderr, "essc build: ar failed for '%s'\n", archive);
        sb_free(&command);
        free(archive);
        return 0;
    }
    sb_free(&command);
    free(archive);
    return 1;
}

static int run_c_exe(Build *b, const char *out_dir, CBuildExe *target)
{
    char *output = path_join(out_dir, target->name);
    StrBuf command;
    int ok;
    size_t i;

    if (outputs_are_newer(output, target->source, target->objects,
                          target->object_count)) {
        printf("up-to-date %s\n", target->name);
        free(output);
        return 1;
    }

    sb_init(&command);
    ok = sb_append(&command, build_cc_name(b)) &&
         append_flag_strings(b, &command) &&
         sb_append(&command, " ") &&
         sb_append_quoted(&command, target->source);
    for (i = 0; ok && i < target->object_count; ++i) {
        ok = sb_append(&command, " ") &&
             sb_append_quoted(&command, target->objects[i]);
    }
    for (i = 0; ok && i < b->link_lib_count; ++i) {
        ok = sb_append(&command, " -l") && sb_append(&command, b->link_libs[i]);
    }
    ok = ok && sb_append(&command, " -o ") &&
         sb_append_quoted(&command, output);
    if (!ok) {
        fprintf(stderr, "essc build: cannot prepare the C link command\n");
        sb_free(&command);
        free(output);
        return 0;
    }
    printf("  build %s\n", target->name);
    fflush(stdout);
    if (!run_command(command.data)) {
        fprintf(stderr, "essc build: C link failed for '%s'\n", target->name);
        sb_free(&command);
        free(output);
        return 0;
    }
    sb_free(&command);
    free(output);
    return 1;
}

static int run_manifest(Build *b, const char *essc_path)
{
    const char *out_dir = b->out_dir != NULL ? b->out_dir : "build";
    size_t i;

    if (!mkdir_p(out_dir)) {
        fprintf(stderr, "essc build: cannot create output directory '%s'\n", out_dir);
        return 0;
    }
    for (i = 0; i < b->c_object_count; ++i) {
        if (!run_c_object(b, out_dir, &b->c_objects[i])) {
            return 0;
        }
    }
    for (i = 0; i < b->static_lib_count; ++i) {
        if (!run_static_lib(out_dir, &b->static_libs[i])) {
            return 0;
        }
    }
    for (i = 0; i < b->exe_count; ++i) {
        char *output = path_join(out_dir, b->exe_names[i]);
        char *quoted_essc;
        char *quoted_src;
        char *quoted_out;
        size_t cap;
        size_t o;
        char *command;
        size_t used = 0;
        int n;

        if (output_is_newer(output, b->exe_sources[i])) {
            printf("up-to-date %s\n", b->exe_names[i]);
            free(output);
            continue;
        }

        quoted_essc = quote_arg(essc_path);
        quoted_src = quote_arg(b->exe_sources[i]);
        quoted_out = quote_arg(output);
        cap = 128 + 4 * (strlen(quoted_essc) + strlen(quoted_src) +
                         strlen(quoted_out) +
                         (b->target != NULL ? strlen(b->target) : 0));

        for (o = 0; o < b->option_count; ++o) {
            cap += 4 * (strlen(b->options[o]) + 4);
        }
        for (o = 0; o < b->link_lib_count; ++o) {
            cap += 4 * (strlen(b->link_libs[o]) + 4);
        }
        command = (char *)ess_malloc(cap);
        n = snprintf(command, cap, "%s %s -o %s",
                     quoted_essc, quoted_src, quoted_out);
        if (n < 0 || (size_t)n >= cap) {
            fprintf(stderr, "essc build: command line is too long\n");
            free(quoted_essc);
            free(quoted_src);
            free(quoted_out);
            free(command);
            free(output);
            return 0;
        }
        used = (size_t)n;

        if (b->target != NULL) {
            char target_flag[256];
            char *quoted_target;
            int tn;
            if (b->target[0] == '-') {
                tn = snprintf(target_flag, sizeof(target_flag), "%s", b->target);
            } else {
                tn = snprintf(target_flag, sizeof(target_flag), "--target=%s",
                              b->target);
            }
            if (tn < 0 || (size_t)tn >= sizeof(target_flag)) {
                fprintf(stderr, "essc build: target name is too long\n");
                free(quoted_essc);
                free(quoted_src);
                free(quoted_out);
                free(command);
                free(output);
                return 0;
            }
            quoted_target = quote_arg(target_flag);
            n = snprintf(command + used, cap - used, " %s", quoted_target);
            free(quoted_target);
            if (n < 0 || (size_t)n >= cap - used) {
                fprintf(stderr, "essc build: command line is too long\n");
                free(quoted_essc);
                free(quoted_src);
                free(quoted_out);
                free(command);
                free(output);
                return 0;
            }
            used += (size_t)n;
        }
        for (o = 0; o < b->option_count; ++o) {
            char *quoted_opt = quote_arg(b->options[o]);
            n = snprintf(command + used, cap - used, " %s", quoted_opt);
            free(quoted_opt);
            if (n < 0 || (size_t)n >= cap - used) {
                fprintf(stderr, "essc build: command line is too long\n");
                free(quoted_essc);
                free(quoted_src);
                free(quoted_out);
                free(command);
                free(output);
                return 0;
            }
            used += (size_t)n;
        }
        for (o = 0; o < b->link_lib_count; ++o) {
            n = snprintf(command + used, cap - used, " -l%s", b->link_libs[o]);
            if (n < 0 || (size_t)n >= cap - used) {
                fprintf(stderr, "essc build: command line is too long\n");
                free(quoted_essc);
                free(quoted_src);
                free(quoted_out);
                free(command);
                free(output);
                return 0;
            }
            used += (size_t)n;
        }
        printf("  build %s\n", b->exe_names[i]);
        fflush(stdout);
        if (!run_command(command)) {
            fprintf(stderr, "essc build: failed to build '%s' from '%s'\n",
                    b->exe_names[i], b->exe_sources[i]);
            free(quoted_essc);
            free(quoted_src);
            free(quoted_out);
            free(command);
            free(output);
            return 0;
        }
        free(quoted_essc);
        free(quoted_src);
        free(quoted_out);
        free(command);
        free(output);
    }
    for (i = 0; i < b->c_exe_count; ++i) {
        if (!run_c_exe(b, out_dir, &b->c_exes[i])) {
            return 0;
        }
    }
    for (i = 0; i < b->command_count; ++i) {
        printf("  run %s\n", b->commands[i]);
        fflush(stdout);
        if (!run_command(b->commands[i])) {
            fprintf(stderr, "essc build: command failed: %s\n", b->commands[i]);
            return 0;
        }
    }
    return 1;
}

static char *read_file(const char *path)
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

static char *absolute_program_path(const char *arg0)
{
    char cwd[4096];
    char *joined;
    size_t cwd_len;
    size_t arg_len;

    if (strchr(arg0, '/') == NULL && strchr(arg0, '\\') == NULL) {
        return ess_strndup(arg0, strlen(arg0));
    }
    if (arg0[0] == '/' || arg0[0] == '\\' ||
        (arg0[0] != '\0' && arg0[1] == ':')) {
        return ess_strndup(arg0, strlen(arg0));
    }
    if (ess_getcwd(cwd, sizeof(cwd)) == NULL) {
        return ess_strndup(arg0, strlen(arg0));
    }
    cwd_len = strlen(cwd);
    arg_len = strlen(arg0);
    joined = (char *)ess_malloc(cwd_len + arg_len + 2);
    memcpy(joined, cwd, cwd_len);
    joined[cwd_len] = '/';
    memcpy(joined + cwd_len + 1, arg0, arg_len + 1);
    return joined;
}

int build_run(const char *essc_arg0, int argc, char **argv)
{
    const char *build_file = "build.ess";
    char *essc_path;
    char *source;
    char *build_dir;
    TokenList tokens;
    Program *program = NULL;
    const Function *main_fn;
    Build build;
    Value ignored;
    int i;
    char err[256];

    for (i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "-f") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "essc build: -f needs a build file\n");
                return 1;
            }
            build_file = argv[++i];
        } else {
            fprintf(stderr, "essc build: unknown option '%s'\n", argv[i]);
            return 1;
        }
    }

    source = read_file(build_file);
    if (source == NULL) {
        fprintf(stderr, "essc build: cannot open '%s'\n", build_file);
        return 1;
    }
    if (!lexer_tokenize(source, &tokens, err, sizeof(err))) {
        fprintf(stderr, "essc: %s: %s\n", build_file, err);
        free(source);
        return 1;
    }
    if (!parser_parse_file(tokens.items, tokens.count, build_file, &program,
                           err, sizeof(err))) {
        fprintf(stderr, "essc: %s: %s\n", build_file, err);
        lexer_free(&tokens);
        free(source);
        return 1;
    }
    main_fn = find_function(program, "main");
    if (main_fn == NULL) {
        fprintf(stderr, "essc build: '%s' has no 'main' function\n", build_file);
        ast_free_program(program);
        lexer_free(&tokens);
        free(source);
        return 1;
    }

    essc_path = absolute_program_path(essc_arg0);
    build_dir = path_dirname(build_file);
    if (ess_chdir(build_dir) != 0) {
        fprintf(stderr, "essc build: cannot enter '%s'\n", build_dir);
        free(build_dir);
        free(essc_path);
        ast_free_program(program);
        lexer_free(&tokens);
        free(source);
        return 1;
    }
    free(build_dir);

    memset(&build, 0, sizeof(build));
    build.program = program;
    if (!call_function(&build, main_fn, NULL, 0, &ignored)) {
        fprintf(stderr, "essc build: %s\n",
                build.error[0] != '\0' ? build.error : "build script failed");
        free(essc_path);
        ast_free_program(program);
        lexer_free(&tokens);
        free(source);
        return 1;
    }
    if (ignored.kind == VAL_INT && ignored.integer != 0) {
        fprintf(stderr, "essc build: build script returned %lld\n",
                ignored.integer);
        free(essc_path);
        ast_free_program(program);
        lexer_free(&tokens);
        free(source);
        return 1;
    }

    i = run_manifest(&build, essc_path) ? 0 : 1;
    free(essc_path);
    ast_free_program(program);
    lexer_free(&tokens);
    free(source);
    return i;
}
