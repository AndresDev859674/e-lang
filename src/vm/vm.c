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

/* Live arena allocations. Indexed and write accesses are confined to these
 * regions (or to the immutable string table), so a malformed .essb cannot make
 * the interpreter read or write arbitrary host memory. */
#define VM_MAX_REGIONS 64

/* Each user-function call snapshots the whole slot file so recursion gets a
 * fresh frame; the depth cap keeps the VM deterministic and bounded. */
#define VM_MAX_CALL_DEPTH 64

typedef struct {
    unsigned long long base;
    unsigned long long size;
} VmRegion;

typedef struct {
    long long slots[VM_SLOTS];
    VmRegion regions[VM_MAX_REGIONS];
    size_t region_count;
    const Bytecode *bc;
    size_t pc;
    long long frame_slots[VM_MAX_CALL_DEPTH][VM_SLOTS];
    size_t frame_pc[VM_MAX_CALL_DEPTH];
    long long frame_dest[VM_MAX_CALL_DEPTH];
    int depth;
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

static int region_add(VM *vm, unsigned long long base, unsigned long long size)
{
    if (size == 0) {
        return 1;
    }
    if (vm->region_count >= VM_MAX_REGIONS) {
        return 0;
    }
    vm->regions[vm->region_count].base = base;
    vm->regions[vm->region_count].size = size;
    ++vm->region_count;
    return 1;
}

/* Returns the region containing addr. A strictly contained region wins over a
 * one-past-the-end region, so adjacent arenas do not shadow each other. */
static VmRegion *region_at(VM *vm, unsigned long long addr)
{
    size_t i;
    for (i = 0; i < vm->region_count; ++i) {
        VmRegion *region = &vm->regions[i];
        if (addr >= region->base && addr - region->base < region->size) {
            return region;
        }
    }
    for (i = 0; i < vm->region_count; ++i) {
        VmRegion *region = &vm->regions[i];
        if (addr >= region->base && addr - region->base == region->size) {
            return region;
        }
    }
    return NULL;
}

static int region_remove(VM *vm, unsigned long long base)
{
    size_t i;
    for (i = 0; i < vm->region_count; ++i) {
        if (vm->regions[i].base == base) {
            vm->regions[i] = vm->regions[vm->region_count - 1];
            --vm->region_count;
            return 1;
        }
    }
    return 0;
}

/* String literals are immutable but may be read (including their trailing
 * NUL). Interior pointers produced by address arithmetic are accepted. */
static int string_contains(const Bytecode *bc, unsigned long long addr,
                           unsigned long long length)
{
    size_t i;
    for (i = 0; i < bc->string_count; ++i) {
        unsigned long long base = (unsigned long long)(uintptr_t)bc->strings[i];
        unsigned long long limit = (unsigned long long)bc->string_lens[i] + 1;
        if (addr >= base && addr - base <= limit &&
            length <= limit - (addr - base)) {
            return 1;
        }
    }
    return 0;
}

/* Bytes available for a read beginning at addr in the immutable string table. */
static int string_remaining(const Bytecode *bc, unsigned long long addr,
                            unsigned long long *out)
{
    size_t i;
    for (i = 0; i < bc->string_count; ++i) {
        unsigned long long base = (unsigned long long)(uintptr_t)bc->strings[i];
        unsigned long long limit = (unsigned long long)bc->string_lens[i] + 1;
        if (addr >= base && addr - base <= limit) {
            *out = limit - (addr - base);
            return 1;
        }
    }
    return 0;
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
            *r = (long long)((unsigned long long)*p + (unsigned long long)*q);
            break;

        case OP_SUB:
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size) ||
                !slot_ptr(&vm, instr->c, &r, err, err_size)) return 0;
            *r = (long long)((unsigned long long)*p - (unsigned long long)*q);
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
            unsigned long long capacity;
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size)) return 0;
            if (instr->c < 0 ||
                (unsigned long long)instr->c > (unsigned long long)(size_t)-1) {
                snprintf(err, err_size, "invalid arena size");
                return 0;
            }
            capacity = (unsigned long long)instr->c;
            *p = capacity == 0 ? 0 : (long long)(uintptr_t)ess_malloc((size_t)capacity);
            *q = 0;
            if (capacity != 0 &&
                !region_add(&vm, (unsigned long long)(uintptr_t)*p, capacity)) {
                free(as_bytes(*p));
                *p = 0;
                snprintf(err, err_size, "too many active arenas");
                return 0;
            }
            break;
        }

        case OP_ARENA_END: {
            unsigned long long base;
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size)) return 0;
            base = (unsigned long long)(uintptr_t)*p;
            if (base != 0) {
                if (!region_remove(&vm, base)) {
                    snprintf(err, err_size, "arena end without matching begin");
                    return 0;
                }
                free(as_bytes(*p));
            }
            *p = 0;
            *q = 0;
            break;
        }

        case OP_ALLOC: {
            long long used;
            long long size;
            unsigned long long base;
            unsigned long long offset;
            VmRegion *region;
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size) ||
                !slot_ptr(&vm, instr->c, &r, err, err_size)) return 0;
            used = *q;
            size = *r;
            if (size < 0 || used < 0) {
                *exit_code = 1; /* same as native arena overflow */
                return 1;
            }
            base = (unsigned long long)(uintptr_t)*p;
            if (size == 0 && used == 0) {
                offset = 0;
            } else {
                region = region_at(&vm, base);
                if (region == NULL) {
                    snprintf(err, err_size, "allocation outside an arena");
                    return 0;
                }
                offset = base - region->base;
                if ((unsigned long long)used > region->size - offset ||
                    (unsigned long long)size >
                        region->size - offset - (unsigned long long)used) {
                    *exit_code = 1; /* same as native arena overflow */
                    return 1;
                }
                offset += (unsigned long long)used;
            }
            if (!slot_ptr(&vm, instr->d, &r, err, err_size)) return 0;
            *r = (long long)(uintptr_t)(base + offset);
            *q = used + size;
            break;
        }

        case OP_INDEX_LOAD: {
            const unsigned char *addr;
            long long value;
            long long index;
            unsigned long long base;
            unsigned long long offset;
            unsigned long long remaining;
            VmRegion *region;
            int size = elem_size(instr->c);
            if (size == 0) {
                snprintf(err, err_size, "invalid element size");
                return 0;
            }
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size) ||
                !slot_ptr(&vm, instr->d, &r, err, err_size)) return 0;
            index = *q;
            if (index < 0) {
                snprintf(err, err_size, "negative index");
                return 0;
            }
            base = (unsigned long long)(uintptr_t)*p;
            region = region_at(&vm, base);
            if (region != NULL) {
                offset = base - region->base;
                remaining = region->size - offset;
            } else if (!string_remaining(bc, base, &remaining)) {
                snprintf(err, err_size, "index outside an arena");
                return 0;
            }
            if ((unsigned long long)index >=
                remaining / (unsigned long long)size) {
                snprintf(err, err_size, "index out of arena bounds");
                return 0;
            }
            addr = as_bytes(*p) +
                   (unsigned long long)index * (unsigned long long)size;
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
            long long index;
            unsigned long long base;
            unsigned long long offset;
            unsigned long long remaining;
            VmRegion *region;
            int size = elem_size(instr->c);
            if (size == 0) {
                snprintf(err, err_size, "invalid element size");
                return 0;
            }
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size) ||
                !slot_ptr(&vm, instr->d, &r, err, err_size)) return 0;
            index = *q;
            if (index < 0) {
                snprintf(err, err_size, "negative index");
                return 0;
            }
            base = (unsigned long long)(uintptr_t)*p;
            region = region_at(&vm, base);
            if (region == NULL) {
                snprintf(err, err_size, "index outside an arena");
                return 0;
            }
            offset = base - region->base;
            remaining = region->size - offset;
            if ((unsigned long long)index >=
                remaining / (unsigned long long)size) {
                snprintf(err, err_size, "index out of arena bounds");
                return 0;
            }
            addr = as_bytes(*p) +
                   (unsigned long long)index * (unsigned long long)size;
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
            *q = instr->b >= 0 && instr->b < 64
                ? (long long)((unsigned long long)*p << instr->b) : 0;
            break;

        case OP_OR:
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size) ||
                !slot_ptr(&vm, instr->c, &r, err, err_size)) return 0;
            *r = *p | *q;
            break;

        case OP_NEG:
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size)) return 0;
            *q = (long long)(0ULL - (unsigned long long)*p);
            break;

        case OP_NOT:
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size)) return 0;
            *q = *p == 0 ? 1 : 0;
            break;

        case OP_BNOT:
            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size)) return 0;
            *q = ~*p;
            break;

        case OP_JMP:
            if (instr->a < 0 || (size_t)instr->a >= bc->count) {
                snprintf(err, err_size, "jump target out of range");
                return 0;
            }
            vm.pc = (size_t)instr->a;
            break;

        case OP_JE:
            if (!slot_ptr(&vm, instr->a, &p, err, err_size)) return 0;
            if (*p == instr->b) {
                if (instr->c < 0 || (size_t)instr->c >= bc->count) {
                    snprintf(err, err_size, "jump target out of range");
                    return 0;
                }
                vm.pc = (size_t)instr->c;
            }
            break;

        case OP_CALL: {
            long long i;
            if (vm.depth >= VM_MAX_CALL_DEPTH) {
                snprintf(err, err_size, "call depth limit reached");
                return 0;
            }
            if (instr->a < 0 || (size_t)instr->a >= bc->count) {
                snprintf(err, err_size, "call target out of range");
                return 0;
            }
            if (instr->c < 0 || instr->c > VM_SLOTS ||
                instr->b < 0 || instr->b + instr->c > VM_SLOTS) {
                snprintf(err, err_size, "call argument range out of bounds");
                return 0;
            }
            memcpy(vm.frame_slots[vm.depth], vm.slots, sizeof(vm.slots));
            vm.frame_pc[vm.depth] = vm.pc;
            vm.frame_dest[vm.depth] = instr->d;
            for (i = 0; i < instr->c; ++i) {
                vm.slots[i] = vm.slots[instr->b + i];
            }
            ++vm.depth;
            vm.pc = (size_t)instr->a;
            break;
        }

        case OP_FRET: {
            long long value;
            if (!slot_ptr(&vm, instr->a, &p, err, err_size)) return 0;
            value = *p;
            if (vm.depth == 0) {
                *exit_code = (int)value;
                return 1;
            }
            --vm.depth;
            memcpy(vm.slots, vm.frame_slots[vm.depth], sizeof(vm.slots));
            vm.pc = vm.frame_pc[vm.depth];
            if (!slot_ptr(&vm, vm.frame_dest[vm.depth], &q, err, err_size)) return 0;
            *q = value;
            break;
        }

        case OP_WRITE: {
            int fd;
            const char *text;
            size_t length;
            unsigned long long ptr;
            VmRegion *region;
            FILE *stream;

            if (!slot_ptr(&vm, instr->a, &p, err, err_size) ||
                !slot_ptr(&vm, instr->b, &q, err, err_size) ||
                !slot_ptr(&vm, instr->c, &r, err, err_size)) return 0;
            fd = (int)*p;
            length = *r > 0 ? (size_t)*r : 0;
            ptr = (unsigned long long)(uintptr_t)*q;
            if (fd == 1 || fd == 2) {
                if (length > 0) {
                    region = region_at(&vm, ptr);
                    if (region != NULL) {
                        unsigned long long offset = ptr - region->base;
                        if ((unsigned long long)length >
                            region->size - offset) {
                            snprintf(err, err_size,
                                     "VM write outside arena bounds");
                            return 0;
                        }
                    } else if (!string_contains(bc, ptr,
                                                (unsigned long long)length)) {
                        snprintf(err, err_size,
                                 "VM write outside known memory");
                        return 0;
                    }
                }
                stream = fd == 1 ? stdout : stderr;
                text = (const char *)(uintptr_t)*q;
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
