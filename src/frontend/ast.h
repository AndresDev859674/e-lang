#ifndef ESS_AST_H
#define ESS_AST_H

#include <stddef.h>

typedef enum {
    TYPE_INVALID = 0,
    TYPE_U8,
    TYPE_U16,
    TYPE_U64,
    TYPE_UINT,              /* u1 .. u64, width in Expr/Stmt/Symbol */
    TYPE_BIN,               /* bin<N> */
    TYPE_PTR,               /* ptr<T>: width holds the target width */
    TYPE_STR,               /* session-backed dynamic string */
    TYPE_VEC                /* session-backed dynamic array vec<T> */
} EssType;

/* Byte order is resolved by the analyzer: ENDIAN_DEFAULT means "use the
 * endianness selected with --endian". */
typedef enum {
    ENDIAN_DEFAULT = -1,
    ENDIAN_LITTLE = 0,
    ENDIAN_BIG = 1
} Endian;

typedef struct BitStruct BitStruct;

typedef enum {
    UNOP_NEG = 0,           /* -x */
    UNOP_NOT,               /* !x */
    UNOP_BNOT               /* ~x */
} UnOp;

typedef enum {
    BINOP_ADD = 0,
    BINOP_SUB,
    BINOP_MUL,
    BINOP_DIV,
    BINOP_MOD,
    BINOP_SHL,
    BINOP_SHR,
    BINOP_AND,
    BINOP_OR,
    BINOP_XOR,
    BINOP_EQ,
    BINOP_NE,
    BINOP_LT,
    BINOP_LE,
    BINOP_GT,
    BINOP_GE
} BinOp;

typedef enum {
    EXPR_INT = 0,
    EXPR_STRING,
    EXPR_IDENT,
    EXPR_INDEX,
    EXPR_ALLOC,
    EXPR_MOVE,
    EXPR_BINARY,
    EXPR_BITPACK,
    EXPR_FIELD,            /* str.ptr, str.len, vec.len */
    EXPR_BUILTIN,          /* argc, argv, sys_open, sys_read, sys_run */
    EXPR_UNARY,            /* -x, !x, ~x */
    EXPR_CALL              /* user-defined function call */
} ExprKind;

typedef struct Expr {
    ExprKind kind;
    long long int_value;        /* EXPR_INT */
    size_t string_index;        /* EXPR_STRING, index into Program.strings */
    char *name;                 /* IDENT / INDEX / MOVE / BITPACK struct name */
    struct Expr *sub;           /* INDEX index, ALLOC size, BINARY left */
    struct Expr *right;         /* BINARY right */
    struct Expr **items;        /* BITPACK field values */
    size_t item_count;          /* BITPACK field values */
    struct Expr **args;         /* BUILTIN / CALL arguments */
    size_t arg_count;           /* BUILTIN / CALL arguments */
    int op;                     /* BINARY: BinOp; UNARY: UnOp */
    int str_concat;             /* BINARY: string concatenation on str */
    size_t string_length;       /* EXPR_STRING: byte length */
    char *field;                /* EXPR_FIELD: field name */
    int base_is_vec;            /* INDEX: base is vec<T>, not ptr<T> */
    size_t slot;                /* resolved stack slot (IDENT / INDEX) */
    const char *reg_name;       /* non-NULL for register-bound variables */
    long long arena_id;         /* resolved arena owner, -1 for none */
    size_t base_slot;           /* ALLOC: arena base pointer slot */
    size_t used_slot;           /* ALLOC: arena used-bytes slot */
    long long capacity;         /* ALLOC: arena capacity */
    EssType type;               /* IDENT / MOVE: resolved type */
    int endian;                 /* resolved byte order, ENDIAN_DEFAULT if none */
    int elem_size;              /* INDEX: pointee width in bytes */
    int width;                  /* uN / bin<N> bit width */
    const BitStruct *layout;    /* BITPACK: resolved bitstruct */
    int total_bits;             /* BITPACK: packed result width */
    int line;
} Expr;

typedef struct Stmt Stmt;

typedef enum {
    STMT_LET = 0,
    STMT_REG,
    STMT_ASSIGN,
    STMT_CALL,
    STMT_RET,
    STMT_BLOCK,
    STMT_ARENA,
    STMT_SESSION,           /* session <size> { ... } memory session */
    STMT_HIGH,              /* @high { ... } lexical block */
    STMT_LOW,               /* @low { ... } lexical block */
    STMT_VEC_PUSH,          /* vec.push(value); */
    STMT_INDEX_SET,
    STMT_RAW,
    STMT_ASM,
    STMT_IF,
    STMT_WHILE
} StmtKind;

struct Stmt {
    StmtKind kind;
    char *name;                 /* LET / REG / ASSIGN / CALL / INDEX_SET */
    char *reg_name;             /* REG: physical register */
    EssType type;               /* LET / REG / ASSIGN */
    int width;                  /* LET / REG / ASSIGN: fixed bit width */
    int endian;                 /* resolved byte order for stored values */
    int elem_type;              /* LET vec<T>: element type */
    int elem_width;             /* LET vec<T>: element bit width */
    int elem_size;              /* INDEX_SET / VEC_PUSH: element width in bytes */
    Expr value;                 /* LET / REG / ASSIGN / RET / INDEX_SET / VEC_PUSH */
    Expr index;                 /* INDEX_SET */
    int base_is_vec;            /* INDEX_SET: base is vec<T> */
    Expr *args;                 /* CALL */
    size_t arg_count;           /* CALL */
    int user_call;              /* CALL: resolved to a user-defined function */
    Expr *bytes;                /* RAW: literal bytes */
    size_t byte_count;          /* RAW */
    char **asm_lines;           /* ASM: verbatim NASM lines */
    size_t asm_count;           /* ASM */
    Stmt *body;                 /* BLOCK, ARENA, SESSION, HIGH, LOW, IF-then, WHILE */
    size_t body_count;          /* BLOCK, ARENA, SESSION, HIGH, LOW, IF-then, WHILE */
    Expr cond;                  /* IF, WHILE */
    Stmt *else_body;            /* IF */
    size_t else_count;          /* IF */
    size_t then_stack_bytes;    /* IF */
    size_t else_stack_bytes;    /* IF */
    long long capacity;         /* ARENA, SESSION */
    size_t base_slot;           /* ARENA */
    size_t used_slot;           /* ARENA */
    size_t stack_bytes;         /* BLOCK, ARENA, SESSION, HIGH, LOW: locals on entry */
    size_t slot;                /* LET: resolved stack slot */
    int line;
};

typedef enum {
    MODE_LOW = 0,               /* @low (default): bare-metal */
    MODE_HIGH = 1               /* @high: session-backed ergonomics */
} HybridMode;

typedef struct {
    char *name;
    EssType type;
    int width;
    int endian;
} Param;

typedef struct {
    char *name;
    EssType return_type;
    int return_width;
    int return_endian;
    int mode;                   /* HybridMode: @low or @high */
    Param *params;
    size_t param_count;
    Stmt *body;
    size_t body_count;
    size_t stack_bytes;         /* prologue allocation for direct locals */
    int line;
} Function;

typedef struct {
    char *name;
    int width;
    int is_pad;                 /* zero-filled padding field */
} BitField;

struct BitStruct {
    char *name;
    BitField *fields;
    size_t field_count;
    int total_bits;
    int endian;                 /* declared @endian(...), ENDIAN_DEFAULT if none */
};

typedef struct {
    char *bytes;
    size_t length;
} StringLiteral;

typedef struct {
    Function *functions;
    size_t function_count;
    BitStruct *bitstructs;
    size_t bitstruct_count;
    StringLiteral *strings;
    size_t string_count;
    int default_endian;         /* selected by --endian, ENDIAN_LITTLE by default */
} Program;

Program *ast_new_program(void);
void ast_free_program(Program *program);

size_t ast_add_string(Program *program, const unsigned char *bytes, size_t length);
void ast_add_function(Program *program, Function function);
void ast_add_param(Function *function, Param param);
void ast_add_bitstruct(Program *program, BitStruct layout);
const BitStruct *ast_find_bitstruct(const Program *program, const char *name);
void ast_add_field(BitStruct *layout, BitField field);
void ast_add_stmt(Function *function, Stmt stmt);
void ast_add_child_stmt(Stmt *parent, Stmt child);
void ast_add_arg(Stmt *stmt, Expr arg);
void ast_add_byte(Stmt *stmt, Expr byte);
void ast_add_asm_line(Stmt *stmt, char *line);

#endif /* ESS_AST_H */
