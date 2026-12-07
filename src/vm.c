#include "vm.h"

#include "common.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Fixed slot file: tiny, deterministic, and big enough for the whole program.
 * Analyzer slots are 0..127; the backend reserves the rest for registers and
 * expression temporaries. */
#define VM_SLOTS 256

typedef struct {
    long long slots[VM_SLOTS];
    long long arena_cap[VM_SLOTS];
    const Bytecode *bc;
    size_t pc;
} VM;

static int slot_ptr(VM *vm, long long index, long long **out,
                    char *err, size_t err_size)
{
    if (index < 0 || index >= VM_SLOTS) {
        snprintf(err, err_size, "VM slot %lld out of range", index);
        return 0;
    }
    *out = &vm->slots[(size_t)index];
    return 1;
}

static unsigned char *as_bytes(long long value)
{
    return (unsigned char *)(uintptr_t)value;
}

/* OP_INDEX_LOAD/STORE encode the byte order in the sign of the element size:
 * positive is host (little) order, negative is big-endian. */
static int elem_size(long long encoded)
{
    long long size = encoded < 0 ? -encoded : encoded;
    if (size == 1 || size == 2 || size == 4 || size == 8) {
        return (int)size;
    }
    return 0;
}

static long long load_host(const unsigned char *addr, int size)
{
    unsigned long long value = 0;
    int i;
    for (i = size - 1; i >= 0; --i) {
        value = (value << 8) | (unsigned long long)addr[i];
    }
    return (long long)value;
}

static void store_host(unsigned char *addr, int size, long long value)
{
    unsigned long long v = (unsigned long long)value;
    int i;
    for (i = 0; i < size; ++i) {
        addr[i] = (unsigned char)(v >> (8 * i));
    }
}

static long long byte_swap(long long value, int size)
{
    unsigned long long v = (unsigned long long)value;
    unsigned long long out = 0;
    int i;
    for (i = 0; i < size; ++i) {
        out = (out << 8) | (v & 0xFFULL);
        v >>= 8;
    }
    return (long long)out;
}

int vm_run(const Bytecode *bc, int *exit_code, char *err, size_t err_size)
{
    VM vm;
    long long *p;
    long long *q;
    long long *r;

    memset(&vm, 0, sizeof(vm));
    vm.bc = bc;
    *exit_code = 0;

    for (;;) {
        const BCInstr *instr;

        if (vm.pc >= bc->count) {
            break; /* implicit halt */
        }
        instr = &bc->code[vm.pc++];

        switch (instr->op) {
        case OP_NOP:
            break;

        case OP_CONST:
            if (!slot_ptr(&vm, instr->b, &p, err, err_size)) return 0;
            *p = instr->a;
            break;

        case OP_MOV:
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size)) return 0;
            *q = *p;
            break;

        case OP_ADD:
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size) ||
                !slot_ptr(&vm, instr->c, &r, err, err_size)) return 0;
            *r = *p + *q;
            break;

        case OP_SUB:
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size) ||
                !slot_ptr(&vm, instr->c, &r, err, err_size)) return 0;
            *r = *p - *q;
            break;

        case OP_STR:
            if (instr->a < 0 || (size_t)instr->a >= bc->string_count) {
                snprintf(err, err_size, "VM string %lld out of range", instr->a);
                return 0;
            }
            if (!slot_ptr(&vm, instr->b, &p, err, err_size)) return 0;
            *p = (long long)(uintptr_t)bc->strings[(size_t)instr->a];
            break;

        case OP_ARENA_BEGIN: {
            size_t capacity;
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size)) return 0;
            if (instr->c < 0) {
                snprintf(err, err_size, "invalid arena size");
                return 0;
            }
            capacity = (size_t)instr->c;
            *p = capacity == 0 ? 0 : (long long)(uintptr_t)ess_malloc(capacity);
            *q = 0;
            if (instr->a >= 0 && instr->a < VM_SLOTS) {
                vm.arena_cap[(size_t)instr->a] = instr->c;
            }
            break;
        }

        case OP_ARENA_END:
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size)) return 0;
            free(as_bytes(*p));
            *p = 0;
            *q = 0;
            if (instr->a >= 0 && instr->a < VM_SLOTS) {
                vm.arena_cap[(size_t)instr->a] = 0;
            }
            break;

        case OP_ALLOC: {
            long long used;
            long long size;
            unsigned char *ptr;
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size) ||
                !slot_ptr(&vm, instr->c, &r, err, err_size)) return 0;
            used = *q;
            size = *r;
            if (size < 0 || used < 0 ||
                used + size > vm.arena_cap[(size_t)instr->a]) {
                *exit_code = 1; /* same as native arena overflow */
                return 1;
            }
            ptr = as_bytes(*p) + used;
            if (!slot_ptr(&vm, instr->d, &r, err, err_size)) return 0;
            *r = (long long)(uintptr_t)ptr;
            *q = used + size;
            break;
        }

        case OP_INDEX_LOAD: {
            const unsigned char *addr;
            long long value;
            int size = elem_size(instr->c);
            if (size == 0) {
                snprintf(err, err_size, "invalid element size");
                return 0;
            }
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size) ||
                !slot_ptr(&vm, instr->d, &r, err, err_size)) return 0;
            addr = as_bytes(*p) + *q * size;
            value = load_host(addr, size);
            if (instr->c < 0 && size > 1) {
                value = byte_swap(value, size);
            }
            *r = value;
            break;
        }

        case OP_INDEX_STORE: {
            unsigned char *addr;
            long long value;
            int size = elem_size(instr->c);
            if (size == 0) {
                snprintf(err, err_size, "invalid element size");
                return 0;
            }
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size) ||
                !slot_ptr(&vm, instr->d, &r, err, err_size)) return 0;
            addr = as_bytes(*p) + *q * size;
            value = *r;
            if (instr->c < 0 && size > 1) {
                value = byte_swap(value, size);
            }
            store_host(addr, size, value);
            break;
        }

        case OP_AND_IMM:
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->c, &q, err, err_size)) return 0;
            *q = *p & instr->b;
            break;

        case OP_SHL_IMM:
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->c, &q, err, err_size)) return 0;
            *q = instr->b >= 0 && instr->b < 64 ? *p << instr->b : 0;
            break;

        case OP_OR:
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size) ||
                !slot_ptr(&vm, instr->c, &r, err, err_size)) return 0;
            *r = *p | *q;
            break;

        case OP_WRITE: {
            int fd;
            const char *text;
            size_t length;
            FILE *stream;

            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size) ||
                !slot_ptr(&vm, instr->c, &r, err, err_size)) return 0;
            fd = (int)*p;
            length = *r > 0 ? (size_t)*r : 0;
            text = (const char *)(uintptr_t)*q;
            if (fd == 1 || fd == 2) {
                stream = fd == 1 ? stdout : stderr;
                if (fwrite(text, 1, length, stream) != length) {
                    snprintf(err, err_size, "VM write failed");
                    return 0;
                }
                fflush(stream);
            }
            break;
        }

        case OP_RET:
            if (!slot_ptr(&vm, instr->a, &p, err, err_size)) return 0;
            *exit_code = (int)*p;
            return 1;

        case OP_HALT:
            return 1;

        default:
            snprintf(err, err_size, "unknown VM opcode %u",
                     (unsigned int)instr->op);
            return 0;
        }
    }
    return 1;
}
