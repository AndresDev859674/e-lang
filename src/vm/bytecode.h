#ifndef ESS_BYTECODE_H
#define ESS_BYTECODE_H

#include <stddef.h>

/* Tiny stack-machine instruction set. Each instruction is one opcode plus
 * four 64-bit operands; there is no hidden runtime and no object graph. */
typedef enum {
    OP_NOP = 0,
    OP_CONST,           /* a = imm,       b = dst */
    OP_MOV,             /* a = src,       b = dst */
    OP_ADD,             /* a = lhs,       b = rhs, c = dst */
    OP_SUB,             /* a = lhs,       b = rhs, c = dst */
    OP_STR,             /* a = string id, b = dst */
    OP_ALLOC,           /* a = base, b = used, c = size slot, d = dst */
    OP_INDEX_LOAD,      /* a = base, b = index, c = +/-elem size, d = dst */
    OP_INDEX_STORE,     /* a = base, b = index, c = +/-elem size, d = value */
    OP_ARENA_BEGIN,     /* a = base, b = used, c = capacity */
    OP_ARENA_END,       /* a = base, b = used */
    OP_AND_IMM,         /* a = src, b = mask, c = dst */
    OP_SHL_IMM,         /* a = src, b = shift, c = dst */
    OP_OR,              /* a = lhs, b = rhs, c = dst */
    OP_NEG,             /* a = src, b = dst */
    OP_NOT,             /* a = src, b = dst (logical) */
    OP_BNOT,            /* a = src, b = dst (bitwise) */
    OP_JMP,             /* a = target pc */
    OP_JE,              /* a = slot, b = immediate, c = target pc */
    OP_CALL,            /* a = entry pc, b = arg base, c = arg count, d = dest */
    OP_FRET,            /* a = value slot; returns from the current function */
    OP_WRITE,           /* a = fd slot, b = ptr slot, c = len slot */
    OP_RET,             /* a = exit-code slot */
    OP_HALT
} BCOp;

typedef struct {
    unsigned char op;
    long long a;
    long long b;
    long long c;
    long long d;
} BCInstr;

typedef struct {
    BCInstr *code;
    size_t count;
    size_t cap;
    char **strings;
    size_t *string_lens;
    size_t string_count;
} Bytecode;

void bytecode_new(Bytecode *bc);
void bytecode_free(Bytecode *bc);
void bytecode_emit(Bytecode *bc, unsigned char op, long long a, long long b,
                   long long c, long long d);
size_t bytecode_add_string(Bytecode *bc, const char *bytes, size_t length);

/* Portable raw format: "ESSB", version, instructions, strings. */
int bytecode_write(const Bytecode *bc, const char *path, char *err, size_t err_size);
int bytecode_read(const char *path, Bytecode *out, char *err, size_t err_size);

#endif /* ESS_BYTECODE_H */
