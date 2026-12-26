#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "emit_x86_64_bin.h"

#include "common.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif

/* In-process x86-64 assembler and executable writer.
 *
 * The compiler's x86-64 backend still owns instruction selection; this module
 * encodes its textual output into machine code with an instruction byte
 * emitter, registers labels, patches rel32 references, and writes ELF64 or
 * PE32+ directly. No external assembler or linker is invoked. */

enum {
    SEC_TEXT = 0,
    SEC_RODATA,
    SEC_DATA,
    SEC_BSS,
    SEC_COUNT
};

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
} ByteBuf;

typedef struct {
    char name[256];
    int section;
    uint32_t offset;
} Label;

typedef struct {
    int section;
    uint32_t patch;      /* offset of the disp32 field */
    uint32_t end;        /* offset just past the instruction */
    char target[256];
    int import_index;    /* >= 0: PE IAT slot instead of a label */
} Fixup;

typedef struct {
    char name[128];
    uint32_t iat_rva;
    uint32_t hint_rva;
} Import;

typedef struct {
    ByteBuf sec[SEC_COUNT];
    Label *labels;
    size_t label_count;
    size_t label_cap;
    Fixup *fixups;
    size_t fixup_count;
    size_t fixup_cap;
    Import imports[128];
    size_t import_count;
    char global[256];
    int section;
    int failed;
    char error[256];
} Asm;

/* ---------------- byte buffer ---------------- */

static void buf_reserve(ByteBuf *b, size_t extra)
{
    if (b->len + extra > b->cap) {
        size_t cap = b->cap != 0 ? b->cap : 256;
        while (cap < b->len + extra) {
            cap *= 2;
        }
        b->data = (unsigned char *)ess_realloc(b->data, cap);
        b->cap = cap;
    }
}

static void buf_u8(ByteBuf *b, unsigned value)
{
    buf_reserve(b, 1);
    b->data[b->len++] = (unsigned char)(value & 0xFF);
}

static void buf_u16(ByteBuf *b, uint16_t value)
{
    buf_u8(b, value & 0xFF);
    buf_u8(b, (value >> 8) & 0xFF);
}

static void buf_u32(ByteBuf *b, uint32_t value)
{
    buf_u8(b, value & 0xFF);
    buf_u8(b, (value >> 8) & 0xFF);
    buf_u8(b, (value >> 16) & 0xFF);
    buf_u8(b, (value >> 24) & 0xFF);
}

static void buf_u64(ByteBuf *b, uint64_t value)
{
    buf_u32(b, (uint32_t)(value & 0xFFFFFFFFu));
    buf_u32(b, (uint32_t)(value >> 32));
}

static void buf_bytes(ByteBuf *b, const void *data, size_t len)
{
    if (len == 0) {
        return;
    }
    buf_reserve(b, len);
    memcpy(b->data + b->len, data, len);
    b->len += len;
}

static void buf_patch32(ByteBuf *b, uint32_t offset, uint32_t value)
{
    b->data[offset] = (unsigned char)(value & 0xFF);
    b->data[offset + 1] = (unsigned char)((value >> 8) & 0xFF);
    b->data[offset + 2] = (unsigned char)((value >> 16) & 0xFF);
    b->data[offset + 3] = (unsigned char)((value >> 24) & 0xFF);
}

static void raw_u16(unsigned char *p, uint16_t value)
{
    p[0] = (unsigned char)(value & 0xFF);
    p[1] = (unsigned char)((value >> 8) & 0xFF);
}

static void raw_u32(unsigned char *p, uint32_t value)
{
    p[0] = (unsigned char)(value & 0xFF);
    p[1] = (unsigned char)((value >> 8) & 0xFF);
    p[2] = (unsigned char)((value >> 16) & 0xFF);
    p[3] = (unsigned char)((value >> 24) & 0xFF);
}

static void raw_u64(unsigned char *p, uint64_t value)
{
    raw_u32(p, (uint32_t)value);
    raw_u32(p + 4, (uint32_t)(value >> 32));
}

/* ---------------- labels and fixups ---------------- */

static void asm_error(Asm *a, const char *fmt, ...)
{
    va_list ap;
    if (a->failed) {
        return;
    }
    a->failed = 1;
    va_start(ap, fmt);
    vsnprintf(a->error, sizeof(a->error), fmt, ap);
    va_end(ap);
}

static void qualify(const Asm *a, const char *name, char *out, size_t out_size)
{
    if (name[0] == '.' && a->global[0] != '\0') {
        snprintf(out, out_size, "%s%s", a->global, name);
    } else {
        snprintf(out, out_size, "%s", name);
    }
}

static int label_index(const Asm *a, const char *name)
{
    size_t i;
    for (i = 0; i < a->label_count; ++i) {
        if (strcmp(a->labels[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void add_label(Asm *a, const char *name)
{
    char qualified[256];
    qualify(a, name, qualified, sizeof(qualified));
    if (label_index(a, qualified) >= 0) {
        asm_error(a, "duplicate label '%s'", qualified);
        return;
    }
    if (a->label_count == a->label_cap) {
        a->label_cap = a->label_cap != 0 ? a->label_cap * 2 : 64;
        a->labels = (Label *)ess_realloc(a->labels,
                                        a->label_cap * sizeof(*a->labels));
    }
    snprintf(a->labels[a->label_count].name,
             sizeof(a->labels[a->label_count].name), "%s", qualified);
    a->labels[a->label_count].section = a->section;
    a->labels[a->label_count].offset = (uint32_t)a->sec[a->section].len;
    ++a->label_count;
}

static void add_fixup(Asm *a, uint32_t patch, uint32_t end,
                      const char *target, int import_index)
{
    char qualified[256];
    if (a->fixup_count == a->fixup_cap) {
        a->fixup_cap = a->fixup_cap != 0 ? a->fixup_cap * 2 : 64;
        a->fixups = (Fixup *)ess_realloc(a->fixups,
                                        a->fixup_cap * sizeof(*a->fixups));
    }
    if (import_index >= 0) {
        qualified[0] = '\0';
    } else {
        qualify(a, target, qualified, sizeof(qualified));
    }
    a->fixups[a->fixup_count].section = a->section;
    a->fixups[a->fixup_count].patch = patch;
    a->fixups[a->fixup_count].end = end;
    snprintf(a->fixups[a->fixup_count].target,
             sizeof(a->fixups[a->fixup_count].target), "%s", qualified);
    a->fixups[a->fixup_count].import_index = import_index;
    ++a->fixup_count;
}

static int find_import(const Asm *a, const char *name)
{
    size_t i;
    for (i = 0; i < a->import_count; ++i) {
        if (strcmp(a->imports[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void undecorate(const char *name, char *out, size_t out_size)
{
    const char *p = name;
    size_t n = 0;
    size_t cut;
    if (strncmp(p, "__imp_", 6) == 0) {
        p += 6;
    }
    while (*p == '_') {
        ++p;
    }
    while (n + 1 < out_size && p[n] != '\0') {
        out[n] = p[n];
        ++n;
    }
    out[n] = '\0';
    cut = n;
    while (cut > 0 && out[cut - 1] >= '0' && out[cut - 1] <= '9') {
        --cut;
    }
    if (cut > 0 && out[cut - 1] == '@') {
        out[cut - 1] = '\0';
    }
}

static int add_import(Asm *a, const char *symbol)
{
    char plain[128];
    int index = find_import(a, symbol);
    if (index >= 0) {
        return index;
    }
    undecorate(symbol, plain, sizeof(plain));
    index = find_import(a, plain);
    if (index >= 0) {
        return index;
    }
    if (a->import_count >= sizeof(a->imports) / sizeof(a->imports[0])) {
        asm_error(a, "too many imports");
        return -1;
    }
    snprintf(a->imports[a->import_count].name,
             sizeof(a->imports[a->import_count].name), "%s", plain);
    return (int)a->import_count++;
}

/* ---------------- registers and operands ---------------- */

static const char *const regs64[16] = {
    "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
    "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"
};
static const char *const regs32[16] = {
    "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
    "r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"
};
static const char *const regs16[16] = {
    "ax", "cx", "dx", "bx", "sp", "bp", "si", "di",
    "r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w"
};
static const char *const regs8[16] = {
    "al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil",
    "r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"
};

static int parse_register(const char *text, int *num, int *size)
{
    static const char *const *const tables[4] = { regs8, regs16, regs32, regs64 };
    static const int sizes[4] = { 8, 16, 32, 64 };
    int t;
    int i;
    for (t = 0; t < 4; ++t) {
        for (i = 0; i < 16; ++i) {
            if (strcmp(text, tables[t][i]) == 0) {
                *num = i;
                *size = sizes[t];
                return 1;
            }
        }
    }
    return 0;
}

enum {
    OP_NONE = 0,
    OP_REG,
    OP_IMM,
    OP_MEM,
    OP_LABEL
};

typedef struct {
    int kind;
    int reg;
    int reg_size;
    long long imm;
    char label[256];

    int base;       /* -1 none */
    int index;      /* -1 none */
    int scale;
    long long disp;
    int has_disp;
    int rip;
    int mem_size;   /* explicit byte/word/dword/qword size, 0 unknown */
} Operand;

static long long parse_number(const char *text, int *ok)
{
    int negative = 0;
    unsigned long long value = 0;
    const char *p = text;
    int base = 10;

    *ok = 0;
    while (isspace((unsigned char)*p)) {
        ++p;
    }
    if (*p == '-') {
        negative = 1;
        ++p;
    } else if (*p == '+') {
        ++p;
    }
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        base = 16;
        p += 2;
    } else if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
        base = 2;
        p += 2;
    }
    if (*p == '\0') {
        return 0;
    }
    while (*p != '\0') {
        int digit;
        if (*p == '_') {
            ++p;
            continue;
        }
        if (*p >= '0' && *p <= '9') {
            digit = *p - '0';
        } else if (*p >= 'a' && *p <= 'f') {
            digit = *p - 'a' + 10;
        } else if (*p >= 'A' && *p <= 'F') {
            digit = *p - 'A' + 10;
        } else {
            return 0;
        }
        if (digit >= base) {
            return 0;
        }
        value = value * (unsigned)base + (unsigned)digit;
        ++p;
    }
    *ok = 1;
    return negative ? -(long long)value : (long long)value;
}

static int parse_operand(Asm *a, const char *text, Operand *op);

static void parse_memory(Asm *a, const char *inside, Operand *op)
{
    const char *p = inside;
    op->kind = OP_MEM;
    op->base = -1;
    op->index = -1;
    op->scale = 1;

    while (*p != '\0') {
        char token[64];
        size_t n = 0;
        int sign = 1;
        while (isspace((unsigned char)*p)) {
            ++p;
        }
        if (*p == '+') {
            ++p;
        } else if (*p == '-') {
            sign = -1;
            ++p;
        }
        while (isspace((unsigned char)*p)) {
            ++p;
        }
        while (*p != '\0' && !isspace((unsigned char)*p) && *p != '+' &&
               *p != '-' && *p != '*' && *p != ']' && n + 1 < sizeof(token)) {
            token[n++] = *p++;
        }
        token[n] = '\0';
        if (n == 0) {
            continue;
        }
        if (strcmp(token, "rel") == 0) {
            while (isspace((unsigned char)*p)) {
                ++p;
            }
            n = 0;
            while (*p != '\0' && !isspace((unsigned char)*p) && *p != '+' &&
                   *p != '-' && *p != ']' && n + 1 < sizeof(op->label)) {
                op->label[n++] = *p++;
            }
            op->label[n] = '\0';
            op->rip = 1;
            continue;
        }
        {
            int reg;
            int size;
            if (parse_register(token, &reg, &size)) {
                while (isspace((unsigned char)*p)) {
                    ++p;
                }
                if (*p == '*') {
                    char scale_text[16];
                    size_t sn = 0;
                    ++p;
                    while (isdigit((unsigned char)*p) && sn + 1 < sizeof(scale_text)) {
                        scale_text[sn++] = *p++;
                    }
                    scale_text[sn] = '\0';
                    op->index = reg;
                    op->scale = atoi(scale_text);
                } else if (op->base < 0) {
                    op->base = reg;
                } else {
                    op->index = reg;
                }
                continue;
            }
        }
        {
            int ok;
            long long value = parse_number(token, &ok);
            if (ok) {
                op->disp += sign * value;
                op->has_disp = 1;
                continue;
            }
        }
        asm_error(a, "cannot parse memory operand '%s'", token);
        return;
    }
}

static int parse_operand(Asm *a, const char *text, Operand *op)
{
    char buffer[512];
    size_t len;

    memset(op, 0, sizeof(*op));
    op->base = -1;
    op->index = -1;
    op->scale = 1;
    while (isspace((unsigned char)*text)) {
        ++text;
    }
    snprintf(buffer, sizeof(buffer), "%s", text);
    len = strlen(buffer);
    while (len > 0 && isspace((unsigned char)buffer[len - 1])) {
        buffer[--len] = '\0';
    }
    if (len == 0) {
        op->kind = OP_NONE;
        return 1;
    }

    if (strncmp(buffer, "byte ", 5) == 0) { op->mem_size = 1; memmove(buffer, buffer + 5, strlen(buffer + 5) + 1); }
    else if (strncmp(buffer, "word ", 5) == 0) { op->mem_size = 2; memmove(buffer, buffer + 5, strlen(buffer + 5) + 1); }
    else if (strncmp(buffer, "dword ", 6) == 0) { op->mem_size = 4; memmove(buffer, buffer + 6, strlen(buffer + 6) + 1); }
    else if (strncmp(buffer, "qword ", 6) == 0) { op->mem_size = 8; memmove(buffer, buffer + 6, strlen(buffer + 6) + 1); }

    if (buffer[0] == '[') {
        char *end = strchr(buffer, ']');
        if (end == NULL) {
            asm_error(a, "unterminated memory operand '%s'", text);
            return 0;
        }
        *end = '\0';
        parse_memory(a, buffer + 1, op);
        return !a->failed;
    }

    {
        int reg;
        int size;
        if (parse_register(buffer, &reg, &size)) {
            op->kind = OP_REG;
            op->reg = reg;
            op->reg_size = size;
            return 1;
        }
    }
    {
        int ok;
        long long value = parse_number(buffer, &ok);
        if (ok) {
            op->kind = OP_IMM;
            op->imm = value;
            return 1;
        }
    }
    op->kind = OP_LABEL;
    snprintf(op->label, sizeof(op->label), "%.255s", buffer);
    return 1;
}

/* ---------------- instruction encoding ---------------- */

static void emit_rex(ByteBuf *b, int w, int r, int x, int bb, int force)
{
    int rex = 0x40 | (w ? 8 : 0) | (r ? 4 : 0) | (x ? 2 : 0) | (bb ? 1 : 0);
    if (rex != 0x40 || force) {
        buf_u8(b, (unsigned)rex);
    }
}

static void emit_modrm_reg(ByteBuf *b, int reg, int rm)
{
    buf_u8(b, (unsigned)(0xC0 | ((reg & 7) << 3) | (rm & 7)));
}

static void emit_mem_operand(Asm *a, ByteBuf *b, const Operand *m,
                            int reg, int reg_size, int w,
                            const unsigned char *opcode, size_t opcode_len)
{
    int rex_r = (reg >> 3) & 1;
    int rex_x = (m->index >= 0) ? ((m->index >> 3) & 1) : 0;
    int rex_b = (m->base >= 0) ? ((m->base >> 3) & 1) : 0;
    int force = reg_size == 8 && (reg >= 4 ||
                (m->base >= 4) || (m->index >= 4));

    emit_rex(b, w, rex_r, rex_x, rex_b, force);
    buf_bytes(b, opcode, opcode_len);

    if (m->rip) {
        buf_u8(b, (unsigned)(((reg & 7) << 3) | 0x05));
        add_fixup(a, (uint32_t)b->len, (uint32_t)(b->len + 4), m->label, -1);
        buf_u32(b, 0);
        return;
    }

    if (m->base < 0 && m->index < 0) {
        buf_u8(b, (unsigned)(((reg & 7) << 3) | 0x04));
        buf_u8(b, 0x25);
        buf_u32(b, (uint32_t)m->disp);
        return;
    }

    if (m->index >= 0 || m->base == 4 || m->base == 12) {
        int scale_bits = m->scale == 8 ? 3 : (m->scale == 4 ? 2 : (m->scale == 2 ? 1 : 0));
        buf_u8(b, (unsigned)(0x80 | ((reg & 7) << 3) | 0x04));
        buf_u8(b, (unsigned)((scale_bits << 6) |
                             ((m->index < 0 ? 4 : (m->index & 7)) << 3) |
                             (m->base < 0 ? 5 : (m->base & 7))));
        buf_u32(b, (uint32_t)m->disp);
        return;
    }

    buf_u8(b, (unsigned)(0x80 | ((reg & 7) << 3) | (m->base & 7)));
    buf_u32(b, (uint32_t)m->disp);
}

static void emit_rr(ByteBuf *b, int w, const unsigned char *opcode,
                    size_t opcode_len, int reg, int rm, int reg_size)
{
    int force = reg_size == 8 && (reg >= 4 || rm >= 4);
    emit_rex(b, w, (reg >> 3) & 1, 0, (rm >> 3) & 1, force);
    buf_bytes(b, opcode, opcode_len);
    emit_modrm_reg(b, reg, rm);
}

/* ---------------- per-instruction emitters ---------------- */

static void asm_mov(Asm *a, const Operand *dst, const Operand *src)
{
    ByteBuf *b = &a->sec[a->section];

    if (dst->kind == OP_REG && src->kind == OP_IMM) {
        int w = dst->reg_size == 64;
        int bytes = dst->reg_size / 8;
        emit_rex(b, w, 0, 0, (dst->reg >> 3) & 1,
                 dst->reg_size == 8 && dst->reg >= 4);
        if (dst->reg_size == 8) {
            buf_u8(b, (unsigned)(0xB0 + (dst->reg & 7)));
            buf_u8(b, (unsigned)src->imm);
        } else if (dst->reg_size == 16) {
            buf_u8(b, 0x66);
            buf_u8(b, (unsigned)(0xB8 + (dst->reg & 7)));
            buf_u16(b, (uint16_t)src->imm);
        } else if (dst->reg_size == 32) {
            buf_u8(b, (unsigned)(0xB8 + (dst->reg & 7)));
            buf_u32(b, (uint32_t)src->imm);
        } else {
            buf_u8(b, (unsigned)(0xB8 + (dst->reg & 7)));
            buf_u64(b, (uint64_t)src->imm);
        }
        (void)bytes;
        return;
    }
    if (dst->kind == OP_REG && src->kind == OP_REG) {
        unsigned char op = dst->reg_size == 8 ? 0x88 : 0x89;
        if (dst->reg_size == 16) {
            buf_u8(b, 0x66);
        }
        emit_rr(b, dst->reg_size == 64, &op, 1, src->reg, dst->reg,
                dst->reg_size);
        return;
    }
    if (dst->kind == OP_REG && src->kind == OP_MEM) {
        unsigned char op = dst->reg_size == 8 ? 0x8A : 0x8B;
        if (dst->reg_size == 16) {
            buf_u8(b, 0x66);
        }
        emit_mem_operand(a, b, src, dst->reg, dst->reg_size,
                         dst->reg_size == 64, &op, 1);
        return;
    }
    if (dst->kind == OP_MEM && src->kind == OP_REG) {
        unsigned char op = src->reg_size == 8 ? 0x88 : 0x89;
        if (src->reg_size == 16) {
            buf_u8(b, 0x66);
        }
        emit_mem_operand(a, b, dst, src->reg, src->reg_size,
                         src->reg_size == 64, &op, 1);
        return;
    }
    if (dst->kind == OP_MEM && src->kind == OP_IMM) {
        int size = dst->mem_size != 0 ? dst->mem_size
                                    : (src->imm >= -2147483648ll &&
                                       src->imm <= 2147483647ll ? 4 : 8);
        if (size == 1) {
            static const unsigned char op[] = { 0xC6 };
            emit_mem_operand(a, b, dst, 0, 8, 0, op, 1);
            buf_u8(b, (unsigned)src->imm);
        } else if (size == 2) {
            static const unsigned char op[] = { 0xC7 };
            buf_u8(b, 0x66);
            emit_mem_operand(a, b, dst, 0, 16, 0, op, 1);
            buf_u16(b, (uint16_t)src->imm);
        } else if (size == 8) {
            static const unsigned char op[] = { 0xC7 };
            emit_mem_operand(a, b, dst, 0, 64, 1, op, 1);
            buf_u32(b, (uint32_t)src->imm);
        } else {
            static const unsigned char op[] = { 0xC7 };
            emit_mem_operand(a, b, dst, 0, 32, 0, op, 1);
            buf_u32(b, (uint32_t)src->imm);
        }
        return;
    }
    asm_error(a, "unsupported mov operands");
}

static void asm_lea(Asm *a, const Operand *dst, const Operand *src)
{
    ByteBuf *b = &a->sec[a->section];
    static const unsigned char op[] = { 0x8D };
    if (dst->kind != OP_REG || src->kind != OP_MEM) {
        asm_error(a, "lea needs a register and a memory operand");
        return;
    }
    emit_mem_operand(a, b, src, dst->reg, dst->reg_size,
                     dst->reg_size == 64, op, 1);
}

typedef struct {
    const char *name;
    unsigned char op_rm_r;
    unsigned char op_r_rm;
    unsigned char ext;
} AluInfo;

static const AluInfo alu_table[] = {
    { "add", 0x01, 0x03, 0 },
    { "or",  0x09, 0x0B, 1 },
    { "and", 0x21, 0x23, 4 },
    { "sub", 0x29, 0x2B, 5 },
    { "xor", 0x31, 0x33, 6 },
    { "cmp", 0x39, 0x3B, 7 }
};

static void asm_alu(Asm *a, const char *name, const Operand *dst,
                    const Operand *src)
{
    ByteBuf *b = &a->sec[a->section];
    const AluInfo *info = NULL;
    size_t i;
    for (i = 0; i < sizeof(alu_table) / sizeof(alu_table[0]); ++i) {
        if (strcmp(name, alu_table[i].name) == 0) {
            info = &alu_table[i];
            break;
        }
    }
    if (info == NULL) {
        asm_error(a, "unknown ALU instruction '%s'", name);
        return;
    }

    if (dst->kind == OP_REG && src->kind == OP_REG) {
        unsigned char op = (unsigned char)(info->op_r_rm -
            (dst->reg_size == 8 ? 1 : 0));
        if (dst->reg_size == 16) buf_u8(b, 0x66);
        emit_rr(b, dst->reg_size == 64, &op, 1, dst->reg, src->reg,
                dst->reg_size);
        return;
    }
    if (dst->kind == OP_REG && src->kind == OP_MEM) {
        unsigned char op = (unsigned char)(info->op_r_rm -
            (dst->reg_size == 8 ? 1 : 0));
        if (dst->reg_size == 16) buf_u8(b, 0x66);
        emit_mem_operand(a, b, src, dst->reg, dst->reg_size,
                         dst->reg_size == 64, &op, 1);
        return;
    }
    if (dst->kind == OP_MEM && src->kind == OP_REG) {
        unsigned char op = (unsigned char)(info->op_rm_r -
            (src->reg_size == 8 ? 1 : 0));
        if (src->reg_size == 16) buf_u8(b, 0x66);
        emit_mem_operand(a, b, dst, src->reg, src->reg_size,
                         src->reg_size == 64, &op, 1);
        return;
    }
    if (dst->kind == OP_REG && src->kind == OP_IMM) {
        if (dst->reg_size == 8) {
            emit_rex(b, 0, 0, 0, (dst->reg >> 3) & 1,
                     dst->reg >= 4);
            buf_u8(b, 0x80);
            emit_modrm_reg(b, info->ext, dst->reg);
            buf_u8(b, (unsigned)src->imm);
        } else if (src->imm >= -128 && src->imm <= 127) {
            if (dst->reg_size == 16) buf_u8(b, 0x66);
            emit_rex(b, dst->reg_size == 64, 0, 0, (dst->reg >> 3) & 1, 0);
            buf_u8(b, 0x83);
            emit_modrm_reg(b, info->ext, dst->reg);
            buf_u8(b, (unsigned)src->imm);
        } else {
            if (dst->reg_size == 16) buf_u8(b, 0x66);
            emit_rex(b, dst->reg_size == 64, 0, 0, (dst->reg >> 3) & 1, 0);
            buf_u8(b, 0x81);
            emit_modrm_reg(b, info->ext, dst->reg);
            buf_u32(b, (uint32_t)src->imm);
        }
        return;
    }
    if (dst->kind == OP_MEM && src->kind == OP_IMM) {
        unsigned char op = 0x81;
        if (src->imm >= -128 && src->imm <= 127) {
            op = 0x83;
        }
        emit_mem_operand(a, b, dst, info->ext, 32,
                         dst->mem_size == 8, &op, 1);
        if (op == 0x83) {
            buf_u8(b, (unsigned)src->imm);
        } else {
            buf_u32(b, (uint32_t)src->imm);
        }
        return;
    }
    asm_error(a, "unsupported %s operands", name);
}

static void asm_imul(Asm *a, const Operand *dst, const Operand *src)
{
    ByteBuf *b = &a->sec[a->section];
    if (dst->kind != OP_REG) {
        asm_error(a, "imul needs a register destination");
        return;
    }
    if (src->kind == OP_REG) {
        static const unsigned char op[] = { 0x0F, 0xAF };
        emit_rr(b, dst->reg_size == 64, op, 2, dst->reg, src->reg,
                dst->reg_size);
        return;
    }
    if (src->kind == OP_IMM) {
        if (src->imm >= -128 && src->imm <= 127) {
            emit_rex(b, dst->reg_size == 64, (dst->reg >> 3) & 1, 0,
                     (dst->reg >> 3) & 1, 0);
            buf_u8(b, 0x6B);
            emit_modrm_reg(b, dst->reg, dst->reg);
            buf_u8(b, (unsigned)src->imm);
        } else {
            emit_rex(b, dst->reg_size == 64, (dst->reg >> 3) & 1, 0,
                     (dst->reg >> 3) & 1, 0);
            buf_u8(b, 0x69);
            emit_modrm_reg(b, dst->reg, dst->reg);
            buf_u32(b, (uint32_t)src->imm);
        }
        return;
    }
    asm_error(a, "unsupported imul operands");
}

static void asm_group3(Asm *a, const Operand *operand, unsigned ext,
                       int w)
{
    ByteBuf *b = &a->sec[a->section];
    if (operand->kind == OP_REG) {
        emit_rex(b, w, 0, 0, (operand->reg >> 3) & 1, 0);
        buf_u8(b, 0xF7);
        emit_modrm_reg(b, (int)ext, operand->reg);
        return;
    }
    if (operand->kind == OP_MEM) {
        static const unsigned char op[] = { 0xF7 };
        emit_mem_operand(a, b, operand, (int)ext, 32, w, op, 1);
        return;
    }
    asm_error(a, "unsupported operand for unary group");
}

static void asm_shift(Asm *a, const char *name, const Operand *dst,
                      const Operand *src)
{
    ByteBuf *b = &a->sec[a->section];
    unsigned ext = strcmp(name, "shl") == 0 ? 4
                  : (strcmp(name, "shr") == 0 ? 5 : 7);
    int w = dst->kind == OP_REG && dst->reg_size == 64;
    int reg = dst->kind == OP_REG ? dst->reg : 0;

    if (src->kind == OP_REG && src->reg == 1 && src->reg_size == 8) {
        if (dst->kind == OP_REG) {
            emit_rex(b, w, 0, 0, (reg >> 3) & 1, 0);
            buf_u8(b, 0xD3);
            emit_modrm_reg(b, (int)ext, reg);
        } else {
            static const unsigned char op[] = { 0xD3 };
            emit_mem_operand(a, b, dst, (int)ext, 32, w, op, 1);
        }
        return;
    }
    if (src->kind == OP_IMM || src->kind == OP_NONE) {
        int imm = src->kind == OP_IMM ? (int)src->imm : 1;
        if (dst->kind == OP_REG) {
            emit_rex(b, w, 0, 0, (reg >> 3) & 1, 0);
            buf_u8(b, 0xC1);
            emit_modrm_reg(b, (int)ext, reg);
        } else {
            static const unsigned char op[] = { 0xC1 };
            emit_mem_operand(a, b, dst, (int)ext, 32, w, op, 1);
        }
        buf_u8(b, (unsigned)imm);
        return;
    }
    asm_error(a, "unsupported shift operands");
}

static void asm_test(Asm *a, const Operand *dst, const Operand *src)
{
    ByteBuf *b = &a->sec[a->section];
    if (dst->kind == OP_REG && src->kind == OP_REG) {
        static const unsigned char op[] = { 0x85 };
        emit_rr(b, dst->reg_size == 64, op, 1, src->reg, dst->reg,
                dst->reg_size);
        return;
    }
    if (dst->kind == OP_MEM && src->kind == OP_REG) {
        static const unsigned char op[] = { 0x85 };
        emit_mem_operand(a, b, dst, src->reg, src->reg_size,
                         src->reg_size == 64, op, 1);
        return;
    }
    if (dst->kind == OP_REG && src->kind == OP_MEM) {
        static const unsigned char op[] = { 0x85 };
        emit_mem_operand(a, b, src, dst->reg, dst->reg_size,
                         dst->reg_size == 64, op, 1);
        return;
    }
    if (dst->kind == OP_REG && src->kind == OP_IMM) {
        emit_rex(b, dst->reg_size == 64, 0, 0, (dst->reg >> 3) & 1, 0);
        buf_u8(b, 0xF7);
        emit_modrm_reg(b, 0, dst->reg);
        buf_u32(b, (uint32_t)src->imm);
        return;
    }
    asm_error(a, "unsupported test operands");
}

static void asm_inc(Asm *a, const Operand *operand)
{
    ByteBuf *b = &a->sec[a->section];
    int w = (operand->kind == OP_MEM && operand->mem_size == 8) ||
            (operand->kind == OP_REG && operand->reg_size == 64);
    if (operand->kind == OP_REG) {
        emit_rex(b, w, 0, 0, (operand->reg >> 3) & 1, 0);
        buf_u8(b, 0xFF);
        emit_modrm_reg(b, 0, operand->reg);
        return;
    }
    if (operand->kind == OP_MEM) {
        static const unsigned char op[] = { 0xFF };
        emit_mem_operand(a, b, operand, 0, 32, w, op, 1);
        return;
    }
    asm_error(a, "unsupported inc operand");
}

static void asm_push_pop(Asm *a, const Operand *operand, int is_push)
{
    ByteBuf *b = &a->sec[a->section];
    if (operand->kind != OP_REG) {
        asm_error(a, "push/pop need a register");
        return;
    }
    if (operand->reg >= 8) {
        buf_u8(b, 0x41);
    }
    buf_u8(b, (unsigned)((is_push ? 0x50 : 0x58) + (operand->reg & 7)));
}

static void asm_movzx(Asm *a, const Operand *dst, const Operand *src)
{
    ByteBuf *b = &a->sec[a->section];
    unsigned char op[2] = { 0x0F, 0xB6 };
    int src_size = src->kind == OP_REG ? src->reg_size
                 : (src->kind == OP_MEM && src->mem_size != 0 ? src->mem_size * 8 : 8);
    if (dst->kind != OP_REG) {
        asm_error(a, "movzx needs a register destination");
        return;
    }
    if (src_size == 16) {
        op[1] = 0xB7;
    }
    if (src->kind == OP_REG) {
        emit_rr(b, dst->reg_size == 64, op, 2, dst->reg, src->reg, dst->reg_size);
    } else if (src->kind == OP_MEM) {
        emit_mem_operand(a, b, src, dst->reg, dst->reg_size,
                         dst->reg_size == 64, op, 2);
    } else {
        asm_error(a, "unsupported movzx operands");
    }
}

static void asm_setcc(Asm *a, const char *name, const Operand *operand)
{
    ByteBuf *b = &a->sec[a->section];
    unsigned char opcode = 0;
    if (strcmp(name, "sete") == 0 || strcmp(name, "setz") == 0) opcode = 0x94;
    else if (strcmp(name, "setne") == 0 || strcmp(name, "setnz") == 0) opcode = 0x95;
    else if (strcmp(name, "setl") == 0) opcode = 0x9C;
    else if (strcmp(name, "setle") == 0) opcode = 0x9E;
    else if (strcmp(name, "setg") == 0) opcode = 0x9F;
    else if (strcmp(name, "setge") == 0) opcode = 0x9D;
    else if (strcmp(name, "seta") == 0) opcode = 0x97;
    else if (strcmp(name, "setae") == 0) opcode = 0x93;
    else if (strcmp(name, "setb") == 0) opcode = 0x92;
    else { asm_error(a, "unsupported setcc '%s'", name); return; }
    if (operand->kind != OP_REG || operand->reg_size != 8) {
        asm_error(a, "setcc needs an 8-bit register");
        return;
    }
    if (operand->reg >= 8) {
        buf_u8(b, 0x41);
    } else if (operand->reg >= 4) {
        buf_u8(b, 0x40);
    }
    buf_u8(b, 0x0F);
    buf_u8(b, opcode);
    emit_modrm_reg(b, 0, operand->reg);
}

static void asm_branch(Asm *a, const char *name, const Operand *operand)
{
    ByteBuf *b = &a->sec[a->section];
    unsigned char cc = 0;
    int is_jmp = strcmp(name, "jmp") == 0;
    int is_call = strcmp(name, "call") == 0;

    if (operand->kind != OP_LABEL) {
        if (is_call && operand->kind == OP_REG) {
            emit_rex(b, 0, 0, 0, (operand->reg >> 3) & 1, 0);
            buf_u8(b, 0xFF);
            emit_modrm_reg(b, 2, operand->reg);
            return;
        }
        if (is_call && operand->kind == OP_MEM) {
            buf_u8(b, 0xFF);
            emit_mem_operand(a, b, operand, 2, 32, 0,
                             (const unsigned char *)"", 0);
            return;
        }
        asm_error(a, "branch target must be a label");
        return;
    }

    if (is_call) {
        int import = find_import(a, operand->label);
        if (import >= 0) {
            buf_u8(b, 0xFF);
            buf_u8(b, 0x15);
            add_fixup(a, (uint32_t)b->len, (uint32_t)(b->len + 4),
                      "", import);
            buf_u32(b, 0);
            return;
        }
        buf_u8(b, 0xE8);
        add_fixup(a, (uint32_t)b->len, (uint32_t)(b->len + 4),
                  operand->label, -1);
        buf_u32(b, 0);
        return;
    }
    if (is_jmp) {
        buf_u8(b, 0xE9);
        add_fixup(a, (uint32_t)b->len, (uint32_t)(b->len + 4),
                  operand->label, -1);
        buf_u32(b, 0);
        return;
    }

    if (strcmp(name, "je") == 0 || strcmp(name, "jz") == 0) cc = 0x84;
    else if (strcmp(name, "jne") == 0 || strcmp(name, "jnz") == 0) cc = 0x85;
    else if (strcmp(name, "jb") == 0 || strcmp(name, "jc") == 0 || strcmp(name, "jnae") == 0) cc = 0x82;
    else if (strcmp(name, "jae") == 0 || strcmp(name, "jnc") == 0) cc = 0x83;
    else if (strcmp(name, "ja") == 0) cc = 0x87;
    else if (strcmp(name, "jl") == 0) cc = 0x8C;
    else if (strcmp(name, "jge") == 0) cc = 0x8D;
    else if (strcmp(name, "jle") == 0) cc = 0x8E;
    else if (strcmp(name, "jg") == 0) cc = 0x8F;
    else if (strcmp(name, "js") == 0) cc = 0x88;
    else if (strcmp(name, "jns") == 0) cc = 0x89;
    else { asm_error(a, "unsupported branch '%s'", name); return; }

    buf_u8(b, 0x0F);
    buf_u8(b, cc);
    add_fixup(a, (uint32_t)b->len, (uint32_t)(b->len + 4),
              operand->label, -1);
    buf_u32(b, 0);
}

/* ---------------- line assembly ---------------- */

static void emit_data_values(Asm *a, const char *text, int size)
{
    ByteBuf *b = &a->sec[a->section];
    const char *p = text;
    while (*p != '\0') {
        char token[128];
        size_t n = 0;
        int ok;
        long long value;
        while (isspace((unsigned char)*p) || *p == ',') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        while (*p != '\0' && *p != ',' && !isspace((unsigned char)*p) &&
               n + 1 < sizeof(token)) {
            token[n++] = *p++;
        }
        token[n] = '\0';
        value = parse_number(token, &ok);
        if (!ok) {
            asm_error(a, "unsupported data value '%s'", token);
            return;
        }
        if (size == 1) buf_u8(b, (unsigned)value);
        else if (size == 2) buf_u16(b, (uint16_t)value);
        else if (size == 4) buf_u32(b, (uint32_t)value);
        else buf_u64(b, (uint64_t)value);
    }
}

static void assemble_line(Asm *a, const char *text)
{
    char line[1024];
    char *p;
    char *label_end;
    char mnemonic[64];
    size_t mlen = 0;
    const char *operands;
    Operand ops[4];
    size_t op_count = 0;

    snprintf(line, sizeof(line), "%s", text);
    p = strchr(line, ';');
    if (p != NULL) {
        *p = '\0';
    }
    p = line;
    while (isspace((unsigned char)*p)) {
        ++p;
    }
    if (*p == '\0') {
        return;
    }

    label_end = strchr(p, ':');
    if (label_end != NULL) {
        char label[256];
        size_t n = (size_t)(label_end - p);
        if (n >= sizeof(label)) {
            n = sizeof(label) - 1;
        }
        memcpy(label, p, n);
        label[n] = '\0';
        add_label(a, label);
        if (label[0] != '.') {
            snprintf(a->global, sizeof(a->global), "%s", label);
        }
        p = label_end + 1;
        while (isspace((unsigned char)*p)) {
            ++p;
        }
        if (*p == '\0') {
            return;
        }
    }

    if (strncmp(p, "default ", 8) == 0 || strncmp(p, "global ", 7) == 0) {
        return;
    }
    if (strncmp(p, "section ", 8) == 0) {
        const char *name = p + 8;
        while (isspace((unsigned char)*name)) {
            ++name;
        }
        if (strncmp(name, ".text", 5) == 0) a->section = SEC_TEXT;
        else if (strncmp(name, ".rodata", 7) == 0 || strncmp(name, ".rdata", 6) == 0) a->section = SEC_RODATA;
        else if (strncmp(name, ".data", 5) == 0) a->section = SEC_DATA;
        else if (strncmp(name, ".bss", 4) == 0) a->section = SEC_BSS;
        return;
    }
    if (strncmp(p, "extern ", 7) == 0) {
        char symbol[128];
        snprintf(symbol, sizeof(symbol), "%s", p + 7);
        {
            char *end = symbol;
            while (*end != '\0' && !isspace((unsigned char)*end)) {
                ++end;
            }
            *end = '\0';
        }
        add_import(a, symbol);
        return;
    }

    while (*p != '\0' && !isspace((unsigned char)*p) && mlen + 1 < sizeof(mnemonic)) {
        mnemonic[mlen++] = *p++;
    }
    mnemonic[mlen] = '\0';
    while (isspace((unsigned char)*p)) {
        ++p;
    }
    operands = p;

    if (strcmp(mnemonic, "db") == 0 || strcmp(mnemonic, "dw") == 0 ||
        strcmp(mnemonic, "dd") == 0 || strcmp(mnemonic, "dq") == 0) {
        emit_data_values(a, operands,
                         mnemonic[1] == 'b' ? 1 : (mnemonic[1] == 'w' ? 2
                         : (mnemonic[1] == 'd' ? 4 : 8)));
        return;
    }

    if (*operands != '\0') {
        char operand_text[768];
        size_t n = 0;
        const char *q = operands;
        int depth = 0;
        while (*q != '\0') {
            char c = *q++;
            if (c == '[') ++depth;
            if (c == ']') --depth;
            if (c == ',' && depth == 0) {
                operand_text[n] = '\0';
                if (op_count >= 4 || !parse_operand(a, operand_text, &ops[op_count])) {
                    return;
                }
                ++op_count;
                n = 0;
                continue;
            }
            if (n + 1 < sizeof(operand_text)) {
                operand_text[n++] = c;
            }
        }
        operand_text[n] = '\0';
        if (op_count >= 4 || !parse_operand(a, operand_text, &ops[op_count])) {
            return;
        }
        ++op_count;
    }

    if (strcmp(mnemonic, "mov") == 0 && op_count == 2) {
        asm_mov(a, &ops[0], &ops[1]);
    } else if (strcmp(mnemonic, "lea") == 0 && op_count == 2) {
        asm_lea(a, &ops[0], &ops[1]);
    } else if ((strcmp(mnemonic, "add") == 0 || strcmp(mnemonic, "sub") == 0 ||
                strcmp(mnemonic, "and") == 0 || strcmp(mnemonic, "or") == 0 ||
                strcmp(mnemonic, "xor") == 0 || strcmp(mnemonic, "cmp") == 0) &&
               op_count == 2) {
        asm_alu(a, mnemonic, &ops[0], &ops[1]);
    } else if (strcmp(mnemonic, "imul") == 0 && op_count == 2) {
        asm_imul(a, &ops[0], &ops[1]);
    } else if (strcmp(mnemonic, "div") == 0 && op_count == 1) {
        asm_group3(a, &ops[0], 6, 1);
    } else if (strcmp(mnemonic, "idiv") == 0 && op_count == 1) {
        asm_group3(a, &ops[0], 7, 1);
    } else if (strcmp(mnemonic, "neg") == 0 && op_count == 1) {
        asm_group3(a, &ops[0], 3, ops[0].reg_size == 64);
    } else if (strcmp(mnemonic, "not") == 0 && op_count == 1) {
        asm_group3(a, &ops[0], 2, ops[0].reg_size == 64);
    } else if ((strcmp(mnemonic, "shl") == 0 || strcmp(mnemonic, "shr") == 0 ||
                strcmp(mnemonic, "sar") == 0) && (op_count == 1 || op_count == 2)) {
        Operand none;
        memset(&none, 0, sizeof(none));
        asm_shift(a, mnemonic, &ops[0], op_count == 2 ? &ops[1] : &none);
    } else if (strcmp(mnemonic, "test") == 0 && op_count == 2) {
        asm_test(a, &ops[0], &ops[1]);
    } else if (strcmp(mnemonic, "inc") == 0 && op_count == 1) {
        asm_inc(a, &ops[0]);
    } else if ((strcmp(mnemonic, "push") == 0 || strcmp(mnemonic, "pop") == 0) &&
               op_count == 1) {
        asm_push_pop(a, &ops[0], mnemonic[1] == 'u');
    } else if (strcmp(mnemonic, "movzx") == 0 && op_count == 2) {
        asm_movzx(a, &ops[0], &ops[1]);
    } else if (strncmp(mnemonic, "set", 3) == 0 && op_count == 1) {
        asm_setcc(a, mnemonic, &ops[0]);
    } else if ((strcmp(mnemonic, "jmp") == 0 || strcmp(mnemonic, "call") == 0 ||
                (mnemonic[0] == 'j' && mnemonic[1] != '\0')) &&
               op_count == 1) {
        asm_branch(a, mnemonic, &ops[0]);
    } else if (strcmp(mnemonic, "ret") == 0) {
        buf_u8(&a->sec[a->section], 0xC3);
    } else if (strcmp(mnemonic, "leave") == 0) {
        buf_u8(&a->sec[a->section], 0xC9);
    } else if (strcmp(mnemonic, "syscall") == 0) {
        buf_u8(&a->sec[a->section], 0x0F);
        buf_u8(&a->sec[a->section], 0x05);
    } else if (strcmp(mnemonic, "int") == 0 && op_count == 1 &&
               ops[0].kind == OP_IMM) {
        buf_u8(&a->sec[a->section], 0xCD);
        buf_u8(&a->sec[a->section], (unsigned)ops[0].imm);
    } else if (strcmp(mnemonic, "nop") == 0) {
        buf_u8(&a->sec[a->section], 0x90);
    } else if (strcmp(mnemonic, "rdtsc") == 0) {
        buf_u8(&a->sec[a->section], 0x0F);
        buf_u8(&a->sec[a->section], 0x31);
    } else {
        asm_error(a, "unsupported instruction '%s'", mnemonic);
    }
}

static void assemble(Asm *a, const char *text)
{
    const char *p = text;
    while (*p != '\0' && !a->failed) {
        const char *end = strchr(p, '\n');
        size_t n = end != NULL ? (size_t)(end - p) : strlen(p);
        char line[1024];
        if (n >= sizeof(line)) {
            n = sizeof(line) - 1;
        }
        memcpy(line, p, n);
        line[n] = '\0';
        assemble_line(a, line);
        p += n;
        if (*p == '\n') {
            ++p;
        }
    }
}

/* ---------------- fixups ---------------- */

static uint32_t section_va(const uint32_t va[SEC_COUNT], int section)
{
    return va[section];
}

static int resolve_fixups(Asm *a, const uint32_t va[SEC_COUNT],
                          char *err, size_t err_size)
{
    size_t i;
    for (i = 0; i < a->fixup_count; ++i) {
        Fixup *f = &a->fixups[i];
        uint32_t target;
        uint32_t source;
        int32_t disp;
        if (f->import_index >= 0) {
            target = a->imports[f->import_index].iat_rva;
        } else {
            int li = label_index(a, f->target);
            if (li < 0) {
                snprintf(err, err_size, "undefined label '%s'", f->target);
                return 0;
            }
            target = section_va(va, a->labels[li].section) + a->labels[li].offset;
        }
        source = section_va(va, f->section) + f->end;
        disp = (int32_t)(target - source);
        buf_patch32(&a->sec[f->section], f->patch, (uint32_t)disp);
    }
    return 1;
}

static int find_label(const Asm *a, const char *name, uint32_t *offset)
{
    int index = label_index(a, name);
    if (index < 0) {
        return 0;
    }
    *offset = a->labels[index].offset;
    return 1;
}

/* ---------------- ELF64 writer ---------------- */

static void elf_header(unsigned char *h, uint64_t entry, uint64_t phoff,
                       uint16_t phnum)
{
    memset(h, 0, 64);
    h[0] = 0x7F;
    h[1] = 'E';
    h[2] = 'L';
    h[3] = 'F';
    h[4] = 2;   /* ELFCLASS64 */
    h[5] = 1;   /* little endian */
    h[6] = 1;   /* EV_CURRENT */
    raw_u16(h + 16, 2);       /* ET_EXEC */
    raw_u16(h + 18, 62);      /* EM_X86_64 */
    raw_u32(h + 20, 1);       /* EV_CURRENT */
    raw_u64(h + 24, entry);
    raw_u64(h + 32, phoff);
    raw_u64(h + 40, 0);       /* e_shoff */
    raw_u32(h + 48, 0);       /* e_flags */
    raw_u16(h + 52, 64);      /* e_ehsize */
    raw_u16(h + 54, 56);      /* e_phentsize */
    raw_u16(h + 56, phnum);
    raw_u16(h + 58, 0);       /* e_shentsize */
    raw_u16(h + 60, 0);       /* e_shnum */
    raw_u16(h + 62, 0);       /* e_shstrndx */
}

static void elf_phdr(unsigned char *p, uint32_t type, uint32_t flags,
                     uint64_t offset, uint64_t vaddr, uint64_t filesz,
                     uint64_t memsz)
{
    memset(p, 0, 56);
    raw_u32(p + 0, type);
    raw_u32(p + 4, flags);
    raw_u64(p + 8, offset);
    raw_u64(p + 16, vaddr);
    raw_u64(p + 24, vaddr);
    raw_u64(p + 32, filesz);
    raw_u64(p + 40, memsz);
    raw_u64(p + 48, 0x1000);
}

static int build_elf_image(Asm *a, unsigned char **out_data, size_t *out_len,
                           char *err, size_t err_size)
{
    uint32_t va[SEC_COUNT];
    uint32_t text_off = 0x1000;
    uint32_t rodata_off;
    uint32_t data_off;
    uint32_t file_size;
    uint64_t entry;
    uint32_t entry_off;
    uint16_t phnum;
    unsigned char *image;
    unsigned char ehdr[64];

    if (a->import_count > 0) {
        snprintf(err, err_size,
                 "external symbol '%s' requires the linker on ELF",
                 a->imports[0].name);
        return 0;
    }
    rodata_off = (uint32_t)((text_off + a->sec[SEC_TEXT].len + 15) & ~15u);
    data_off = (uint32_t)((rodata_off + a->sec[SEC_RODATA].len + 0xFFFu) & ~0xFFFu);
    va[SEC_TEXT] = 0x400000u + text_off;
    va[SEC_RODATA] = 0x400000u + rodata_off;
    va[SEC_DATA] = 0x400000u + data_off;
    va[SEC_BSS] = 0x400000u + data_off + (uint32_t)a->sec[SEC_DATA].len;

    if (!find_label(a, "_start", &entry_off)) {
        snprintf(err, err_size, "no '_start' entry label");
        return 0;
    }
    entry = (uint64_t)va[SEC_TEXT] + entry_off;

    if (!resolve_fixups(a, va, err, err_size)) {
        return 0;
    }

    phnum = a->sec[SEC_DATA].len > 0 ? 2 : 1;
    file_size = data_off + (uint32_t)a->sec[SEC_DATA].len;
    image = (unsigned char *)ess_malloc(file_size);
    memset(image, 0, file_size);

    elf_header(ehdr, entry, 64, phnum);
    memcpy(image, ehdr, 64);
    elf_phdr(image + 64, 1, 5, 0, 0x400000u,
             (uint64_t)rodata_off + a->sec[SEC_RODATA].len,
             (uint64_t)rodata_off + a->sec[SEC_RODATA].len);
    if (phnum == 2) {
        elf_phdr(image + 64 + 56, 1, 6, data_off,
                 0x400000ull + data_off, a->sec[SEC_DATA].len,
                 a->sec[SEC_DATA].len);
    }
    if (a->sec[SEC_TEXT].len > 0) {
        memcpy(image + text_off, a->sec[SEC_TEXT].data, a->sec[SEC_TEXT].len);
    }
    if (a->sec[SEC_RODATA].len > 0) {
        memcpy(image + rodata_off, a->sec[SEC_RODATA].data,
               a->sec[SEC_RODATA].len);
    }
    if (a->sec[SEC_DATA].len > 0) {
        memcpy(image + data_off, a->sec[SEC_DATA].data, a->sec[SEC_DATA].len);
    }

    *out_data = image;
    *out_len = file_size;
    return 1;
}

/* ---------------- PE32+ writer ---------------- */

static void pe_section_header(unsigned char *p, const char *name,
                              uint32_t vsize, uint32_t rva,
                              uint32_t raw_size, uint32_t raw_ptr,
                              uint32_t characteristics)
{
    size_t n = strlen(name);
    memset(p, 0, 40);
    if (n > 8) {
        n = 8;
    }
    memcpy(p, name, n);
    raw_u32(p + 8, vsize);
    raw_u32(p + 12, rva);
    raw_u32(p + 16, raw_size);
    raw_u32(p + 20, raw_ptr);
    raw_u32(p + 36, characteristics);
}

static int build_pe64_image(Asm *a, unsigned char **out_data,
                            size_t *out_len, char *err, size_t err_size)
{
    uint32_t va[SEC_COUNT];
    uint32_t text_rva = 0x1000;
    uint32_t rdata_rva;
    uint32_t data_rva;
    uint32_t bss_rva;
    uint32_t text_size = (uint32_t)a->sec[SEC_TEXT].len;
    uint32_t data_size = (uint32_t)a->sec[SEC_DATA].len;
    uint32_t bss_size = (uint32_t)a->sec[SEC_BSS].len;
    uint32_t ptr = 8;
    uint32_t n = (uint32_t)a->import_count;
    uint32_t import_off = (uint32_t)((a->sec[SEC_RODATA].len + 15) & ~15u);
    uint32_t desc_off;
    uint32_t int_off;
    uint32_t iat_off;
    uint32_t dll_rva;
    uint32_t rdata_size;
    uint32_t entry_off;
    uint32_t entry_rva;
    uint32_t opt_size = 240;
    uint32_t nsec = 0;
    uint32_t text_raw = (text_size + 0x1FFu) & ~0x1FFu;
    uint32_t rdata_raw;
    uint32_t data_raw = (data_size + 0x1FFu) & ~0x1FFu;
    uint32_t header_end;
    uint32_t headers_size;
    uint32_t text_off;
    uint32_t rdata_off;
    uint32_t data_off;
    uint32_t i;
    ByteBuf rdata;
    unsigned char *headers;
    unsigned char *opt;
    unsigned char *coff;
    unsigned char *dirs;
    unsigned char *image;
    uint32_t file_size;

    memset(&rdata, 0, sizeof(rdata));
    buf_bytes(&rdata, a->sec[SEC_RODATA].data, a->sec[SEC_RODATA].len);
    while (rdata.len < import_off) {
        buf_u8(&rdata, 0);
    }

    desc_off = (uint32_t)rdata.len;
    for (i = 0; i < 40; ++i) buf_u8(&rdata, 0);
    int_off = (uint32_t)rdata.len;
    for (i = 0; i < (n + 1) * ptr; ++i) buf_u8(&rdata, 0);
    iat_off = (uint32_t)rdata.len;
    for (i = 0; i < (n + 1) * ptr; ++i) buf_u8(&rdata, 0);
    for (i = 0; i < n; ++i) {
        a->imports[i].hint_rva = (uint32_t)rdata.len;
        buf_u16(&rdata, 0);
        buf_bytes(&rdata, a->imports[i].name, strlen(a->imports[i].name) + 1);
        if ((rdata.len & 1u) != 0) buf_u8(&rdata, 0);
    }
    dll_rva = (uint32_t)rdata.len;
    buf_bytes(&rdata, "kernel32.dll", 13);
    while ((rdata.len & 15u) != 0) buf_u8(&rdata, 0);
    rdata_size = (uint32_t)rdata.len;
    rdata_raw = (rdata_size + 0x1FFu) & ~0x1FFu;

    rdata_rva = (text_rva + text_size + 0xFFFu) & ~0xFFFu;
    data_rva = (rdata_rva + rdata_size + 0xFFFu) & ~0xFFFu;
    bss_rva = (data_rva + data_size + 0xFFFu) & ~0xFFFu;
    va[SEC_TEXT] = text_rva;
    va[SEC_RODATA] = rdata_rva;
    va[SEC_DATA] = data_rva;
    va[SEC_BSS] = bss_rva;

    /* Now that the RVAs are known, fill the import tables. */
    {
        unsigned char *base = rdata.data;
        uint32_t iat_rva = rdata_rva + iat_off;
        raw_u32(base + desc_off + 0, rdata_rva + int_off);
        raw_u32(base + desc_off + 4, 0);
        raw_u32(base + desc_off + 8, 0);
        raw_u32(base + desc_off + 12, rdata_rva + dll_rva);
        raw_u32(base + desc_off + 16, iat_rva);
        for (i = 0; i < n; ++i) {
            uint32_t hint = rdata_rva + a->imports[i].hint_rva;
            a->imports[i].iat_rva = iat_rva + i * ptr;
            raw_u64(base + int_off + i * ptr, hint);
            raw_u64(base + iat_off + i * ptr, hint);
        }
    }

    if (!find_label(a, "_start", &entry_off)) {
        free(rdata.data);
        snprintf(err, err_size, "no '_start' entry label");
        return 0;
    }
    entry_rva = text_rva + entry_off;

    if (!resolve_fixups(a, va, err, err_size)) {
        free(rdata.data);
        return 0;
    }

    if (text_size > 0) ++nsec;
    if (rdata_size > 0) ++nsec;
    if (data_size > 0) ++nsec;
    if (bss_size > 0) ++nsec;

    header_end = 0x40u + 4u + 20u + opt_size + nsec * 40u;
    headers_size = (header_end + 0x1FFu) & ~0x1FFu;
    text_off = headers_size;
    rdata_off = text_off + text_raw;
    data_off = rdata_off + rdata_raw;

    headers = (unsigned char *)ess_malloc(headers_size);
    memset(headers, 0, headers_size);
    headers[0] = 'M';
    headers[1] = 'Z';
    raw_u32(headers + 0x3C, 0x40);
    headers[0x40] = 'P';
    headers[0x41] = 'E';
    coff = headers + 0x44;
    raw_u16(coff + 0, 0x8664);
    raw_u16(coff + 2, (uint16_t)nsec);
    raw_u32(coff + 4, 0);
    raw_u32(coff + 8, 0);
    raw_u32(coff + 12, 0);
    raw_u16(coff + 16, (uint16_t)opt_size);
    raw_u16(coff + 18, 0x0023);

    opt = coff + 20;
    raw_u16(opt + 0, 0x20B);
    opt[2] = 1;
    raw_u32(opt + 4, text_raw);
    raw_u32(opt + 8, rdata_raw + data_raw);
    raw_u32(opt + 12, bss_size);
    raw_u32(opt + 16, entry_rva);
    raw_u32(opt + 20, text_rva);
    raw_u64(opt + 24, 0x140000000ull);
    raw_u32(opt + 32, 0x1000);
    raw_u32(opt + 36, 0x200);
    raw_u16(opt + 40, 6);
    raw_u16(opt + 42, 0);
    raw_u16(opt + 44, 0);
    raw_u16(opt + 46, 0);
    raw_u16(opt + 48, 6);
    raw_u16(opt + 50, 0);
    raw_u32(opt + 52, 0);
    raw_u32(opt + 56, ((bss_rva + bss_size) + 0xFFFu) & ~0xFFFu);
    raw_u32(opt + 60, headers_size);
    raw_u32(opt + 64, 0);
    raw_u16(opt + 68, 3);
    raw_u16(opt + 70, 0);
    raw_u64(opt + 72, 0x100000ull);
    raw_u64(opt + 80, 0x1000ull);
    raw_u64(opt + 88, 0x100000ull);
    raw_u64(opt + 96, 0x1000ull);
    raw_u32(opt + 104, 0);
    raw_u32(opt + 108, 16);
    dirs = opt + 112;
    raw_u32(dirs + 1 * 8, rdata_rva + desc_off);
    raw_u32(dirs + 1 * 8 + 4, 40);
    raw_u32(dirs + 12 * 8, rdata_rva + iat_off);
    raw_u32(dirs + 12 * 8 + 4, (n + 1) * ptr);

    {
        uint32_t index = 0;
        unsigned char *sh = opt + opt_size;
        if (text_size > 0) {
            pe_section_header(sh + index * 40, ".text", text_size, text_rva,
                               text_raw, text_off, 0x60000020u);
            ++index;
        }
        if (rdata_size > 0) {
            pe_section_header(sh + index * 40, ".rdata", rdata_size, rdata_rva,
                               rdata_raw, rdata_off, 0x40000040u);
            ++index;
        }
        if (data_size > 0) {
            pe_section_header(sh + index * 40, ".data", data_size, data_rva,
                               data_raw, data_off, 0xC0000040u);
            ++index;
        }
        if (bss_size > 0) {
            pe_section_header(sh + index * 40, ".bss", bss_size, bss_rva,
                               0, 0, 0xC0000080u);
            ++index;
        }
    }

    file_size = data_off + data_raw;
    image = (unsigned char *)ess_malloc(file_size);
    memset(image, 0, file_size);
    memcpy(image, headers, headers_size);
    if (text_size > 0) {
        memcpy(image + text_off, a->sec[SEC_TEXT].data, text_size);
    }
    if (rdata_size > 0) {
        memcpy(image + rdata_off, rdata.data, rdata_size);
    }
    if (data_size > 0) {
        memcpy(image + data_off, a->sec[SEC_DATA].data, data_size);
    }
    free(headers);
    free(rdata.data);
    *out_data = image;
    *out_len = file_size;
    return 1;
}

/* ---------------- entry point ---------------- */

static int write_image_file(const char *path, const unsigned char *image,
                            size_t size, char *err, size_t err_size)
{
    FILE *file = fopen(path, "wb");

    if (file == NULL) {
        snprintf(err, err_size, "cannot create '%s'", path);
        return 0;
    }
    if (fwrite(image, 1, size, file) != size) {
        fclose(file);
        snprintf(err, err_size, "cannot write '%s'", path);
        return 0;
    }
#ifndef _WIN32
    if (fchmod(fileno(file), 0755) != 0) {
        fclose(file);
        snprintf(err, err_size, "cannot make '%s' executable", path);
        return 0;
    }
#endif
    fclose(file);
    return 1;
}

int emit_x86_64_bin_buffer(const char *asm_text, int is_windows,
                           uint8_t **out_data, size_t *out_len,
                           char *err, size_t err_size)
{
    Asm *a = (Asm *)ess_malloc(sizeof(*a));
    unsigned char *image = NULL;
    size_t size = 0;
    int ok = 0;

    *out_data = NULL;
    *out_len = 0;
    memset(a, 0, sizeof(*a));
    a->section = SEC_TEXT;
    assemble(a, asm_text);
    if (a->failed) {
        snprintf(err, err_size, "%s", a->error);
    } else if (is_windows) {
        ok = build_pe64_image(a, &image, &size, err, err_size);
    } else {
        ok = build_elf_image(a, &image, &size, err, err_size);
    }

    if (ok) {
        *out_data = (uint8_t *)image;
        *out_len = size;
    }
    {
        int s;
        for (s = 0; s < SEC_COUNT; ++s) {
            free(a->sec[s].data);
        }
    }
    free(a->labels);
    free(a->fixups);
    free(a);
    return ok;
}

int emit_x86_64_bin(const char *asm_text, const char *output_path,
                    int is_windows, char *err, size_t err_size)
{
    uint8_t *image = NULL;
    size_t size = 0;
    int ok;

    if (!emit_x86_64_bin_buffer(asm_text, is_windows, &image, &size,
                                err, err_size)) {
        return 0;
    }
    ok = write_image_file(output_path, image, size, err, err_size);
    free(image);
    return ok;
}
