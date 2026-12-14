#include "bytecode.h"

#include "common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const unsigned char BC_MAGIC[4] = { 'E', 'S', 'S', 'B' };
static const unsigned int BC_VERSION = 1;

void bytecode_new(Bytecode *bc)
{
    memset(bc, 0, sizeof(*bc));
}

void bytecode_free(Bytecode *bc)
{
    size_t i;
    free(bc->code);
    for (i = 0; i < bc->string_count; ++i) {
        free(bc->strings[i]);
    }
    free(bc->strings);
    free(bc->string_lens);
    bytecode_new(bc);
}

void bytecode_emit(Bytecode *bc, unsigned char op, long long a, long long b,
                   long long c, long long d)
{
    BCInstr *instr;

    if (bc->count == bc->cap) {
        size_t cap;
        if (bc->cap > ((size_t)-1) / (2 * sizeof(*bc->code))) {
            fprintf(stderr, "essc: bytecode too large\n");
            exit(1);
        }
        cap = bc->cap == 0 ? 64 : bc->cap * 2;
        bc->code = (BCInstr *)ess_realloc(bc->code, cap * sizeof(*bc->code));
        bc->cap = cap;
    }
    instr = &bc->code[bc->count++];
    instr->op = op;
    instr->a = a;
    instr->b = b;
    instr->c = c;
    instr->d = d;
}

size_t bytecode_add_string(Bytecode *bc, const char *bytes, size_t length)
{
    char *copy = (char *)ess_malloc(length + 1);
    memcpy(copy, bytes, length);
    copy[length] = '\0';

    bc->strings = (char **)ess_realloc(
        bc->strings, (bc->string_count + 1) * sizeof(*bc->strings));
    bc->string_lens = (size_t *)ess_realloc(
        bc->string_lens, (bc->string_count + 1) * sizeof(*bc->string_lens));
    bc->strings[bc->string_count] = copy;
    bc->string_lens[bc->string_count] = length;
    return bc->string_count++;
}

static int write_all(FILE *file, const void *data, size_t length)
{
    return fwrite(data, 1, length, file) == length;
}

int bytecode_write(const Bytecode *bc, const char *path, char *err, size_t err_size)
{
    FILE *file = fopen(path, "wb");
    unsigned long long count;
    unsigned long long value;
    size_t i;

    if (file == NULL) {
        snprintf(err, err_size, "cannot write '%s'", path);
        return 0;
    }
    if (!write_all(file, BC_MAGIC, sizeof(BC_MAGIC)) ||
        !write_all(file, &BC_VERSION, sizeof(BC_VERSION))) {
        snprintf(err, err_size, "cannot write bytecode header");
        fclose(file);
        return 0;
    }

    count = (unsigned long long)bc->count;
    if (!write_all(file, &count, sizeof(count))) {
        snprintf(err, err_size, "cannot write bytecode size");
        fclose(file);
        return 0;
    }
    for (i = 0; i < bc->count; ++i) {
        const BCInstr *instr = &bc->code[i];
        if (!write_all(file, &instr->op, sizeof(instr->op)) ||
            !write_all(file, &instr->a, sizeof(instr->a)) ||
            !write_all(file, &instr->b, sizeof(instr->b)) ||
            !write_all(file, &instr->c, sizeof(instr->c)) ||
            !write_all(file, &instr->d, sizeof(instr->d))) {
            snprintf(err, err_size, "cannot write bytecode instruction");
            fclose(file);
            return 0;
        }
    }

    count = (unsigned long long)bc->string_count;
    if (!write_all(file, &count, sizeof(count))) {
        snprintf(err, err_size, "cannot write string table");
        fclose(file);
        return 0;
    }
    for (i = 0; i < bc->string_count; ++i) {
        value = (unsigned long long)bc->string_lens[i];
        if (!write_all(file, &value, sizeof(value)) ||
            !write_all(file, bc->strings[i], bc->string_lens[i])) {
            snprintf(err, err_size, "cannot write string literal");
            fclose(file);
            return 0;
        }
    }
    if (fclose(file) != 0) {
        snprintf(err, err_size, "cannot close '%s'", path);
        return 0;
    }
    return 1;
}

static int read_all(FILE *file, void *data, size_t length)
{
    return fread(data, 1, length, file) == length;
}

/* Bytes left after the current position. Used to reject length fields that are
 * larger than the file before attempting a large allocation. */
static int file_remaining(FILE *file, unsigned long long *out)
{
    long current = ftell(file);
    long end;

    if (current < 0 || fseek(file, 0, SEEK_END) != 0) {
        return 0;
    }
    end = ftell(file);
    if (end < 0 || end < current || fseek(file, current, SEEK_SET) != 0) {
        return 0;
    }
    *out = (unsigned long long)(end - current);
    return 1;
}

int bytecode_read(const char *path, Bytecode *out, char *err, size_t err_size)
{
    FILE *file = fopen(path, "rb");
    unsigned char magic[4];
    unsigned int version;
    unsigned long long count;
    size_t i;

    bytecode_new(out);
    if (file == NULL) {
        snprintf(err, err_size, "cannot open '%s'", path);
        return 0;
    }
    if (!read_all(file, magic, sizeof(magic)) ||
        memcmp(magic, BC_MAGIC, sizeof(magic)) != 0 ||
        !read_all(file, &version, sizeof(version)) || version != BC_VERSION) {
        snprintf(err, err_size, "not an E// bytecode file");
        fclose(file);
        return 0;
    }
    if (!read_all(file, &count, sizeof(count)) || count > (1ULL << 20)) {
        snprintf(err, err_size, "invalid bytecode size");
        fclose(file);
        return 0;
    }
    {
        /* On disk each instruction is one opcode plus four 64-bit operands. */
        unsigned long long remaining;
        if (!file_remaining(file, &remaining) ||
            count > remaining / (1ULL + 4ULL * 8ULL)) {
            snprintf(err, err_size, "invalid bytecode size");
            fclose(file);
            return 0;
        }
    }
    for (i = 0; i < (size_t)count; ++i) {
        long long a = 0, b = 0, c = 0, d = 0;
        unsigned char op = 0;
        if (!read_all(file, &op, sizeof(op)) ||
            !read_all(file, &a, sizeof(a)) ||
            !read_all(file, &b, sizeof(b)) ||
            !read_all(file, &c, sizeof(c)) ||
            !read_all(file, &d, sizeof(d))) {
            snprintf(err, err_size, "truncated bytecode");
            fclose(file);
            bytecode_free(out);
            return 0;
        }
        bytecode_emit(out, op, a, b, c, d);
    }

    if (!read_all(file, &count, sizeof(count)) || count > (1ULL << 20)) {
        snprintf(err, err_size, "invalid string table");
        fclose(file);
        bytecode_free(out);
        return 0;
    }
    {
        /* Every string has at least an 8-byte length field. */
        unsigned long long remaining;
        if (!file_remaining(file, &remaining) || count > remaining / 8ULL) {
            snprintf(err, err_size, "invalid string table");
            fclose(file);
            bytecode_free(out);
            return 0;
        }
    }
    for (i = 0; i < (size_t)count; ++i) {
        unsigned long long length;
        unsigned long long remaining;
        char *bytes;
        if (!read_all(file, &length, sizeof(length)) || length > (1ULL << 30)) {
            snprintf(err, err_size, "invalid string literal");
            fclose(file);
            bytecode_free(out);
            return 0;
        }
        if (!file_remaining(file, &remaining) || length > remaining) {
            snprintf(err, err_size, "truncated string literal");
            fclose(file);
            bytecode_free(out);
            return 0;
        }
        bytes = (char *)ess_malloc((size_t)length + 1);
        if (!read_all(file, bytes, (size_t)length)) {
            free(bytes);
            snprintf(err, err_size, "truncated string literal");
            fclose(file);
            bytecode_free(out);
            return 0;
        }
        bytes[length] = '\0';
        out->strings = (char **)ess_realloc(
            out->strings, (out->string_count + 1) * sizeof(*out->strings));
        out->string_lens = (size_t *)ess_realloc(
            out->string_lens, (out->string_count + 1) * sizeof(*out->string_lens));
        out->strings[out->string_count] = bytes;
        out->string_lens[out->string_count] = (size_t)length;
        ++out->string_count;
    }
    fclose(file);
    return 1;
}
