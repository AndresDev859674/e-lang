#include "pe_linker.h"

#include "common.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* COFF object reader and PE32/PE32+ writer. The object is the output of
 * `nasm -f win32` / `nasm -f win64`; the image imports kernel32.dll.
 *
 * Layout produced:
 *   headers (.dos + PE + optional header + section table)
 *   .text   object code, then one 16-byte import thunk per kernel32 symbol
 *   .rdata  object read-only data, then import descriptors, INT, IAT,
 *           hint/name entries, and the DLL name
 *   .data   object writable data
 *   .bss    object uninitialized data (no file bytes)
 */

#define COFF_MACHINE_I386   0x014C
#define COFF_MACHINE_AMD64  0x8664

#define COFF_SCN_CNT_CODE               0x00000020
#define COFF_SCN_CNT_INITIALIZED_DATA   0x00000040
#define COFF_SCN_CNT_UNINITIALIZED_DATA 0x00000080

#define COFF_SYM_CLASS_EXTERNAL 2
#define COFF_SYM_CLASS_STATIC   3

#define IMAGE_REL_AMD64_ADDR64   0x0001
#define IMAGE_REL_AMD64_ADDR32   0x0002
#define IMAGE_REL_AMD64_ADDR32NB 0x0003
#define IMAGE_REL_AMD64_REL32    0x0004
#define IMAGE_REL_AMD64_REL32_1  0x0005
#define IMAGE_REL_AMD64_REL32_2  0x0006
#define IMAGE_REL_AMD64_REL32_3  0x0007
#define IMAGE_REL_AMD64_REL32_4  0x0008
#define IMAGE_REL_AMD64_REL32_5  0x0009

#define IMAGE_REL_I386_DIR32   0x0006
#define IMAGE_REL_I386_DIR32NB 0x0007
#define IMAGE_REL_I386_SECTION 0x000A
#define IMAGE_REL_I386_REL32   0x0014

#define PE_MAX_SECTIONS 64
#define PE_MAX_SYMBOLS  16384
#define PE_MAX_RELOCS   65536
#define PE_MAX_IMPORTS  128

#define PE_SECTION_ALIGN 0x1000u
#define PE_FILE_ALIGN    0x200u
#define PE_IMAGE_BASE32  0x00400000u
#define PE_IMAGE_BASE64  0x140000000ull

enum {
    PE_CLASS_TEXT = 0,
    PE_CLASS_RDATA,
    PE_CLASS_DATA,
    PE_CLASS_BSS
};

typedef struct {
    char name[256];
    uint32_t vsize;
    uint32_t raw_size;
    uint32_t raw_ptr;
    uint32_t reloc_ptr;
    uint32_t characteristics;
    uint16_t reloc_count;
    int cls;
    uint32_t out_offset;
    uint32_t size;
} CoffSection;

typedef struct {
    char name[256];
    uint32_t value;
    int16_t section;
    uint8_t storage;
    int import_index;
} CoffSymbol;

typedef struct {
    uint32_t section;
    uint32_t vaddr;
    uint32_t symbol;
    uint16_t type;
} CoffReloc;

typedef struct {
    char name[128];
    uint32_t iat_va;
    uint32_t thunk_va;
    uint32_t hint_rva;
} PeImport;

typedef struct {
    unsigned char *file;
    size_t file_size;

    CoffSection sections[PE_MAX_SECTIONS];
    uint32_t section_count;
    CoffSymbol symbols[PE_MAX_SYMBOLS];
    uint32_t symbol_count;
    CoffReloc relocs[PE_MAX_RELOCS];
    uint32_t reloc_count;
    PeImport imports[PE_MAX_IMPORTS];
    uint32_t import_count;

    uint32_t text_used;
    uint32_t rdata_used;
    uint32_t data_used;
    uint32_t bss_used;

    uint32_t text_used_aligned;
    uint32_t text_size;
    uint32_t rdata_size;
    uint32_t data_size;
    uint32_t bss_size;

    uint32_t text_rva;
    uint32_t rdata_rva;
    uint32_t data_rva;
    uint32_t bss_rva;

    uint32_t import_off;
    uint32_t import_rva;
    uint32_t int_rva;
    uint32_t iat_rva;
    uint32_t iat_size;
    uint32_t dll_rva;
    uint32_t image_size;

    unsigned char *text;
    unsigned char *rdata;
    unsigned char *data;
    int is64;
} PeLink;

/* ---------------- little-endian byte helpers ---------------- */

static uint16_t rd16(const unsigned char *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const unsigned char *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static void wr16(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
}

static void wr32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}

static void wr64(unsigned char *p, uint64_t v)
{
    wr32(p, (uint32_t)(v & 0xFFFFFFFFu));
    wr32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t align_up(uint32_t value, uint32_t alignment)
{
    return (value + alignment - 1u) & ~(alignment - 1u);
}

static void link_error(char *err, size_t err_size, const char *fmt, ...)
{
    va_list ap;
    if (err_size == 0) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(err, err_size, fmt, ap);
    va_end(ap);
}

/* ---------------- COFF parsing ---------------- */

static void coff_name(const unsigned char *entry, const unsigned char *strtab,
                      size_t strtab_size, char *out, size_t out_size)
{
    uint32_t zero = rd32(entry);
    size_t n = 0;

    if (out_size == 0) {
        return;
    }
    if (zero == 0 && strtab != NULL) {
        uint32_t offset = rd32(entry + 4);
        if ((size_t)offset < strtab_size) {
            const char *name = (const char *)(strtab + offset);
            size_t limit = strtab_size - (size_t)offset;
            while (n + 1 < out_size && n < limit && name[n] != '\0') {
                out[n] = name[n];
                ++n;
            }
        }
    } else {
        while (n < 8 && n + 1 < out_size && entry[n] != '\0') {
            out[n] = (char)entry[n];
            ++n;
        }
    }
    out[n] = '\0';
}

static int section_class(const char *name, uint32_t characteristics)
{
    if (strncmp(name, ".text", 5) == 0) {
        return PE_CLASS_TEXT;
    }
    if (strncmp(name, ".rdata", 6) == 0 ||
        strncmp(name, ".rodata", 7) == 0 ||
        strncmp(name, ".idata", 6) == 0) {
        return PE_CLASS_RDATA;
    }
    if (strncmp(name, ".data", 5) == 0) {
        return PE_CLASS_DATA;
    }
    if (strncmp(name, ".bss", 4) == 0 ||
        (characteristics & COFF_SCN_CNT_UNINITIALIZED_DATA) != 0) {
        return PE_CLASS_BSS;
    }
    if ((characteristics & COFF_SCN_CNT_CODE) != 0) {
        return PE_CLASS_TEXT;
    }
    return PE_CLASS_DATA;
}

static int read_object_file(PeLink *l, const char *path,
                            char *err, size_t err_size)
{
    FILE *file = fopen(path, "rb");
    long length;

    if (file == NULL) {
        link_error(err, err_size, "cannot open COFF object '%s'", path);
        return 0;
    }
    if (fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) < 0 ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        link_error(err, err_size, "cannot size COFF object '%s'", path);
        return 0;
    }
    l->file = (unsigned char *)ess_malloc((size_t)length);
    if (fread(l->file, 1, (size_t)length, file) != (size_t)length) {
        fclose(file);
        link_error(err, err_size, "cannot read COFF object '%s'", path);
        return 0;
    }
    fclose(file);
    l->file_size = (size_t)length;
    return 1;
}

static int parse_coff(PeLink *l, char *err, size_t err_size)
{
    const unsigned char *f = l->file;
    uint16_t machine;
    uint16_t nsect;
    uint16_t opt_size;
    uint32_t sym_ptr;
    uint32_t nsyms;
    const unsigned char *strtab = NULL;
    size_t strtab_size = 0;
    uint32_t i;

    if (l->file_size < 20) {
        link_error(err, err_size, "COFF object is truncated");
        return 0;
    }
    machine = rd16(f);
    if (machine != (l->is64 ? COFF_MACHINE_AMD64 : COFF_MACHINE_I386)) {
        link_error(err, err_size, "unexpected COFF machine 0x%X",
                   (unsigned int)machine);
        return 0;
    }
    nsect = rd16(f + 2);
    sym_ptr = rd32(f + 8);
    nsyms = rd32(f + 12);
    opt_size = rd16(f + 16);

    if (nsyms != 0 && sym_ptr == 0) {
        link_error(err, err_size, "COFF symbol table pointer is invalid");
        return 0;
    }
    if ((uint32_t)nsect > PE_MAX_SECTIONS) {
        link_error(err, err_size, "too many COFF sections");
        return 0;
    }
    if (nsyms > PE_MAX_SYMBOLS) {
        link_error(err, err_size, "too many COFF symbols");
        return 0;
    }
    l->section_count = nsect;
    l->symbol_count = nsyms;

    if (sym_ptr != 0 && nsyms != 0) {
        size_t table_end = (size_t)sym_ptr + (size_t)nsyms * 18u;
        if (table_end + 4u <= l->file_size) {
            strtab = f + table_end;
            strtab_size = rd32(strtab);
            if (strtab_size < 4u || (size_t)strtab_size > l->file_size - table_end) {
                strtab_size = l->file_size - table_end;
            }
        }
    }

    for (i = 0; i < (uint32_t)nsect; ++i) {
        size_t base = 20u + (size_t)opt_size + (size_t)i * 40u;
        CoffSection *s = &l->sections[i];
        if (base + 40u > l->file_size) {
            link_error(err, err_size, "COFF section table is truncated");
            return 0;
        }
        coff_name(f + base, strtab, strtab_size, s->name, sizeof(s->name));
        s->vsize = rd32(f + base + 8);
        s->raw_size = rd32(f + base + 16);
        s->raw_ptr = rd32(f + base + 20);
        s->reloc_ptr = rd32(f + base + 24);
        s->reloc_count = rd16(f + base + 32);
        s->characteristics = rd32(f + base + 36);
        if (s->raw_size != 0 &&
            (size_t)s->raw_ptr + (size_t)s->raw_size > l->file_size) {
            link_error(err, err_size, "COFF section '%s' is truncated", s->name);
            return 0;
        }
    }

    for (i = 0; i < nsyms; ) {
        size_t base = (size_t)sym_ptr + (size_t)i * 18u;
        CoffSymbol *s = &l->symbols[i];
        uint8_t aux;
        uint8_t a;
        if (base + 18u > l->file_size) {
            link_error(err, err_size, "COFF symbol table is truncated");
            return 0;
        }
        coff_name(f + base, strtab, strtab_size, s->name, sizeof(s->name));
        s->value = rd32(f + base + 8);
        s->section = (int16_t)rd16(f + base + 12);
        s->storage = f[base + 16];
        s->import_index = -1;
        aux = f[base + 17];
        for (a = 1; a <= aux && i + a < nsyms; ++a) {
            l->symbols[i + a].name[0] = '\0';
            l->symbols[i + a].storage = 0xFF;
            l->symbols[i + a].import_index = -1;
        }
        i += (uint32_t)aux + 1u;
    }

    for (i = 0; i < (uint32_t)nsect; ++i) {
        CoffSection *s = &l->sections[i];
        uint16_t r;
        if (s->reloc_count != 0 && s->reloc_ptr == 0) {
            link_error(err, err_size, "COFF relocation pointer is invalid");
            return 0;
        }
        for (r = 0; r < s->reloc_count; ++r) {
            size_t base = (size_t)s->reloc_ptr + (size_t)r * 10u;
            CoffReloc *rel;
            if (base + 10u > l->file_size) {
                link_error(err, err_size, "COFF relocation table is truncated");
                return 0;
            }
            if (l->reloc_count >= PE_MAX_RELOCS) {
                link_error(err, err_size, "too many COFF relocations");
                return 0;
            }
            rel = &l->relocs[l->reloc_count++];
            rel->section = i;
            rel->vaddr = rd32(f + base);
            rel->symbol = rd32(f + base + 4);
            rel->type = rd16(f + base + 8);
        }
    }
    return 1;
}

/* ---------------- symbols and imports ---------------- */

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

static int find_import(const PeLink *l, const char *name)
{
    uint32_t i;
    for (i = 0; i < l->import_count; ++i) {
        if (strcmp(l->imports[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int collect_imports(PeLink *l, char *err, size_t err_size)
{
    uint32_t i;
    for (i = 0; i < l->symbol_count; ++i) {
        CoffSymbol *s = &l->symbols[i];
        if (s->section == 0 && s->storage == COFF_SYM_CLASS_EXTERNAL) {
            char plain[128];
            int index;
            undecorate(s->name, plain, sizeof(plain));
            if (plain[0] == '\0') {
                continue;
            }
            index = find_import(l, plain);
            if (index < 0) {
                if (l->import_count >= PE_MAX_IMPORTS) {
                    link_error(err, err_size, "too many kernel32 imports");
                    return 0;
                }
                index = (int)l->import_count++;
                strncpy(l->imports[index].name, plain,
                        sizeof(l->imports[index].name) - 1);
                l->imports[index].name[sizeof(l->imports[index].name) - 1] = '\0';
            }
            s->import_index = index;
        }
    }
    return 1;
}

static uint32_t class_base(const PeLink *l, int cls)
{
    switch (cls) {
    case PE_CLASS_TEXT: return l->text_rva;
    case PE_CLASS_RDATA: return l->rdata_rva;
    case PE_CLASS_DATA: return l->data_rva;
    default: return l->bss_rva;
    }
}

static int resolve_symbol(const PeLink *l, uint32_t index, uint32_t *out,
                          char *err, size_t err_size)
{
    const CoffSymbol *s;
    if (index >= l->symbol_count) {
        link_error(err, err_size, "relocation references symbol %u out of range",
                   (unsigned int)index);
        return 0;
    }
    s = &l->symbols[index];
    if (s->section > 0) {
        const CoffSection *sec;
        if ((uint32_t)s->section > l->section_count) {
            link_error(err, err_size, "symbol '%s' has an invalid section",
                       s->name);
            return 0;
        }
        sec = &l->sections[(uint32_t)s->section - 1u];
        *out = class_base(l, sec->cls) + sec->out_offset + s->value;
        return 1;
    }
    if (s->section == 0) {
        if (s->import_index < 0 ||
            (uint32_t)s->import_index >= l->import_count) {
            link_error(err, err_size, "unresolved external symbol '%s'", s->name);
            return 0;
        }
        *out = l->imports[s->import_index].thunk_va;
        return 1;
    }
    if (s->section == -1) {
        *out = s->value;
        return 1;
    }
    link_error(err, err_size, "unsupported symbol '%s' (section %d)",
               s->name, (int)s->section);
    return 0;
}

/* ---------------- layout ---------------- */

static int layout_image(PeLink *l)
{
    uint32_t i;
    uint32_t ptr = l->is64 ? 8u : 4u;
    uint32_t desc_size = 40u;
    uint32_t int_size;
    uint32_t iat_size;
    uint32_t hint_total = 0;
    uint32_t dll_len = (uint32_t)strlen("kernel32.dll") + 1u;

    for (i = 0; i < l->section_count; ++i) {
        CoffSection *s = &l->sections[i];
        uint32_t size = s->raw_size;
        s->cls = section_class(s->name, s->characteristics);
        if (s->cls == PE_CLASS_BSS && s->vsize > size) {
            size = s->vsize;
        }
        s->size = size;
        switch (s->cls) {
        case PE_CLASS_TEXT:
            l->text_used = align_up(l->text_used, 16);
            s->out_offset = l->text_used;
            l->text_used += size;
            break;
        case PE_CLASS_RDATA:
            l->rdata_used = align_up(l->rdata_used, 16);
            s->out_offset = l->rdata_used;
            l->rdata_used += size;
            break;
        case PE_CLASS_DATA:
            l->data_used = align_up(l->data_used, 16);
            s->out_offset = l->data_used;
            l->data_used += size;
            break;
        default:
            l->bss_used = align_up(l->bss_used, 16);
            s->out_offset = l->bss_used;
            l->bss_used += size;
            break;
        }
    }

    l->text_used_aligned = align_up(l->text_used, 16);
    l->text_size = l->text_used_aligned + l->import_count * 16u;
    l->text_rva = PE_SECTION_ALIGN;

    l->rdata_rva = align_up(l->text_rva + l->text_size, PE_SECTION_ALIGN);
    if (l->import_count > 0) {
        int_size = (l->import_count + 1u) * ptr;
        iat_size = (l->import_count + 1u) * ptr;
        l->import_off = align_up(l->rdata_used, 16);
        l->import_rva = l->rdata_rva + l->import_off;
        l->int_rva = l->import_rva + desc_size;
        l->iat_rva = l->int_rva + int_size;
        l->iat_size = iat_size;
        for (i = 0; i < l->import_count; ++i) {
            uint32_t entry = 2u + (uint32_t)strlen(l->imports[i].name) + 1u;
            entry = (entry + 1u) & ~1u;
            hint_total += entry;
        }
        l->dll_rva = l->iat_rva + iat_size + hint_total;
        l->rdata_size = l->import_off + desc_size + int_size + iat_size +
                        hint_total + dll_len;
        l->rdata_size = align_up(l->rdata_size, 16);
    } else {
        l->import_off = 0;
        l->import_rva = 0;
        l->int_rva = 0;
        l->iat_rva = 0;
        l->iat_size = 0;
        l->dll_rva = 0;
        l->rdata_size = align_up(l->rdata_used, 16);
    }

    l->data_rva = align_up(l->rdata_rva + l->rdata_size, PE_SECTION_ALIGN);
    l->data_size = l->data_used;

    l->bss_rva = align_up(l->data_rva + l->data_size, PE_SECTION_ALIGN);
    l->bss_size = l->bss_used;
    l->image_size = align_up(l->bss_rva + l->bss_size, PE_SECTION_ALIGN);

    for (i = 0; i < l->import_count; ++i) {
        l->imports[i].thunk_va = l->text_rva + l->text_used_aligned + i * 16u;
        l->imports[i].iat_va = l->iat_rva + i * ptr;
    }
    return 1;
}

/* ---------------- materialization ---------------- */

static int materialize(PeLink *l)
{
    uint32_t i;
    uint32_t hint;

    l->text = (unsigned char *)ess_malloc(l->text_size > 0 ? l->text_size : 1);
    l->rdata = (unsigned char *)ess_malloc(l->rdata_size > 0 ? l->rdata_size : 1);
    l->data = (unsigned char *)ess_malloc(l->data_size > 0 ? l->data_size : 1);
    memset(l->text, 0, l->text_size > 0 ? l->text_size : 1);
    memset(l->rdata, 0, l->rdata_size > 0 ? l->rdata_size : 1);
    memset(l->data, 0, l->data_size > 0 ? l->data_size : 1);

    for (i = 0; i < l->section_count; ++i) {
        CoffSection *s = &l->sections[i];
        unsigned char *dst;
        if (s->cls == PE_CLASS_BSS || s->raw_size == 0) {
            continue;
        }
        dst = s->cls == PE_CLASS_TEXT ? l->text
            : (s->cls == PE_CLASS_RDATA ? l->rdata : l->data);
        memcpy(dst + s->out_offset, l->file + s->raw_ptr, s->raw_size);
    }

    /* Import thunks: direct jump through the IAT slot. */
    for (i = 0; i < l->import_count; ++i) {
        unsigned char *t = l->text + l->text_used_aligned + i * 16u;
        t[0] = 0xFF;
        t[1] = 0x25;
        if (l->is64) {
            int64_t disp = (int64_t)l->imports[i].iat_va -
                           (int64_t)(l->imports[i].thunk_va + 6u);
            wr32(t + 2, (uint32_t)(int32_t)disp);
        } else {
            wr32(t + 2, PE_IMAGE_BASE32 + l->imports[i].iat_va);
        }
    }

    if (l->import_count > 0) {
        unsigned char *desc = l->rdata + l->import_off;
        unsigned char *int_table = l->rdata + (l->int_rva - l->rdata_rva);
        unsigned char *iat_table = l->rdata + (l->iat_rva - l->rdata_rva);
        uint32_t running = l->iat_rva + l->iat_size;

        wr32(desc + 0, l->int_rva);       /* OriginalFirstThunk */
        wr32(desc + 4, 0);                /* TimeDateStamp */
        wr32(desc + 8, 0);                /* ForwarderChain */
        wr32(desc + 12, l->dll_rva);      /* Name */
        wr32(desc + 16, l->iat_rva);      /* FirstThunk */
        /* The following 20-byte descriptor stays zero as the terminator. */

        hint = running;
        for (i = 0; i < l->import_count; ++i) {
            uint32_t name_len = (uint32_t)strlen(l->imports[i].name);
            uint32_t entry_size = (2u + name_len + 1u + 1u) & ~1u;
            unsigned char *hint_entry = l->rdata + (hint - l->rdata_rva);
            l->imports[i].hint_rva = hint;
            if (l->is64) {
                wr64(int_table + (size_t)i * 8u, hint);
                wr64(iat_table + (size_t)i * 8u, hint);
            } else {
                wr32(int_table + i * 4u, hint);
                wr32(iat_table + i * 4u, hint);
            }
            wr16(hint_entry, 0);
            memcpy(hint_entry + 2, l->imports[i].name, name_len + 1u);
            hint += entry_size;
        }
        memcpy(l->rdata + (l->dll_rva - l->rdata_rva), "kernel32.dll", 13);
    }
    return 1;
}

/* ---------------- relocation application ---------------- */

enum {
    PE_REL_UNKNOWN = 0,
    PE_REL_REL32,
    PE_REL_ADDR64,
    PE_REL_ADDR32,
    PE_REL_ADDR32NB,
    PE_REL_SECTION
};

static int canonical_reloc(int is64, uint16_t type, int *extra)
{
    *extra = 0;
    if (is64) {
        switch (type) {
        case IMAGE_REL_AMD64_REL32:   return PE_REL_REL32;
        case IMAGE_REL_AMD64_REL32_1: *extra = 1; return PE_REL_REL32;
        case IMAGE_REL_AMD64_REL32_2: *extra = 2; return PE_REL_REL32;
        case IMAGE_REL_AMD64_REL32_3: *extra = 3; return PE_REL_REL32;
        case IMAGE_REL_AMD64_REL32_4: *extra = 4; return PE_REL_REL32;
        case IMAGE_REL_AMD64_REL32_5: *extra = 5; return PE_REL_REL32;
        case IMAGE_REL_AMD64_ADDR64:  return PE_REL_ADDR64;
        case IMAGE_REL_AMD64_ADDR32:  return PE_REL_ADDR32;
        case IMAGE_REL_AMD64_ADDR32NB: return PE_REL_ADDR32NB;
        default: return PE_REL_UNKNOWN;
        }
    }
    switch (type) {
    case IMAGE_REL_I386_DIR32:   return PE_REL_ADDR32;
    case IMAGE_REL_I386_DIR32NB: return PE_REL_ADDR32NB;
    case IMAGE_REL_I386_REL32:   return PE_REL_REL32;
    case IMAGE_REL_I386_SECTION: return PE_REL_SECTION;
    default: return PE_REL_UNKNOWN;
    }
}

static int apply_relocations(PeLink *l, char *err, size_t err_size)
{
    uint32_t r;

    for (r = 0; r < l->reloc_count; ++r) {
        CoffReloc *rel = &l->relocs[r];
        CoffSection *sec = &l->sections[rel->section];
        unsigned char *buf;
        size_t offset;
        size_t limit;
        uint32_t target;
        int extra = 0;
        int kind;

        if (!resolve_symbol(l, rel->symbol, &target, err, err_size)) {
            return 0;
        }
        if (sec->cls == PE_CLASS_BSS) {
            link_error(err, err_size, "relocation in uninitialized section '%s'",
                       sec->name);
            return 0;
        }
        buf = sec->cls == PE_CLASS_TEXT ? l->text
            : (sec->cls == PE_CLASS_RDATA ? l->rdata : l->data);
        limit = sec->cls == PE_CLASS_TEXT ? l->text_size
            : (sec->cls == PE_CLASS_RDATA ? l->rdata_size : l->data_size);
        offset = (size_t)sec->out_offset + (size_t)rel->vaddr;
        kind = canonical_reloc(l->is64, rel->type, &extra);

        if (kind == PE_REL_UNKNOWN) {
            link_error(err, err_size, "unsupported COFF relocation type 0x%X",
                       (unsigned int)rel->type);
            return 0;
        }
        if (kind == PE_REL_SECTION) {
            link_error(err, err_size, "COFF section relocation is not supported");
            return 0;
        }

        if (kind == PE_REL_REL32) {
            int32_t addend;
            int64_t delta;
            if (offset + 4u > limit) {
                link_error(err, err_size, "relocation outside section '%s'", sec->name);
                return 0;
            }
            addend = (int32_t)rd32(buf + offset);
            delta = (int64_t)addend + (int64_t)target -
                    (int64_t)(class_base(l, sec->cls) + rel->vaddr + 4u +
                              (uint32_t)extra);
            if (delta < -2147483648ll || delta > 2147483647ll) {
                link_error(err, err_size, "relative relocation out of range");
                return 0;
            }
            wr32(buf + offset, (uint32_t)(int32_t)delta);
        } else if (kind == PE_REL_ADDR64) {
            uint64_t addend;
            if (offset + 8u > limit) {
                link_error(err, err_size, "relocation outside section '%s'", sec->name);
                return 0;
            }
            addend = rd64(buf + offset);
            wr64(buf + offset, addend + PE_IMAGE_BASE64 + (uint64_t)target);
        } else if (kind == PE_REL_ADDR32) {
            uint32_t addend;
            uint32_t base = l->is64 ? (uint32_t)PE_IMAGE_BASE64 : PE_IMAGE_BASE32;
            if (offset + 4u > limit) {
                link_error(err, err_size, "relocation outside section '%s'", sec->name);
                return 0;
            }
            addend = rd32(buf + offset);
            wr32(buf + offset, addend + base + target);
        } else {
            uint32_t addend;
            if (offset + 4u > limit) {
                link_error(err, err_size, "relocation outside section '%s'", sec->name);
                return 0;
            }
            addend = rd32(buf + offset);
            wr32(buf + offset, addend + target); /* image-relative (RVA) */
        }
    }
    return 1;
}

/* ---------------- PE writing ---------------- */

typedef struct {
    uint32_t rva;
    uint32_t vsize;
    uint32_t raw_size;
    uint32_t raw_ptr;
    uint32_t characteristics;
    const char *name;
    const unsigned char *data;
} PeSection;

static void write_section_header(unsigned char *p, const PeSection *s)
{
    size_t n = strlen(s->name);
    memset(p, 0, 40);
    if (n > 8) {
        n = 8;
    }
    memcpy(p, s->name, n);
    wr32(p + 8, s->vsize);
    wr32(p + 12, s->rva);
    wr32(p + 16, s->raw_size);
    wr32(p + 20, s->raw_ptr);
    wr32(p + 36, s->characteristics);
}

static int write_pe(PeLink *l, const char *path, uint32_t entry_rva,
                    char *err, size_t err_size)
{
    PeSection sections[4];
    uint32_t nsec = 0;
    uint32_t opt_size = l->is64 ? 240u : 224u;
    uint32_t text_raw = align_up(l->text_size, PE_FILE_ALIGN);
    uint32_t rdata_raw = align_up(l->rdata_size, PE_FILE_ALIGN);
    uint32_t data_raw = align_up(l->data_size, PE_FILE_ALIGN);
    uint32_t header_end = 0x40u + 4u + 20u + opt_size;
    uint32_t headers_size;
    uint32_t image_size;
    uint32_t text_off;
    uint32_t rdata_off;
    uint32_t data_off;
    uint32_t machine = l->is64 ? COFF_MACHINE_AMD64 : COFF_MACHINE_I386;
    uint32_t characteristics = l->is64 ? 0x0023u : 0x0103u;
    uint32_t image_base32 = PE_IMAGE_BASE32;
    uint64_t image_base64 = PE_IMAGE_BASE64;
    unsigned char *headers;
    unsigned char *opt;
    unsigned char *coff;
    unsigned char *dirs;
    FILE *file;
    uint32_t i;

    if (l->text_size > 0) {
        sections[nsec].name = ".text";
        sections[nsec].rva = l->text_rva;
        sections[nsec].vsize = l->text_size;
        sections[nsec].raw_size = text_raw;
        sections[nsec].characteristics = 0x60000020u;
        sections[nsec].data = l->text;
        ++nsec;
    }
    if (l->rdata_size > 0) {
        sections[nsec].name = ".rdata";
        sections[nsec].rva = l->rdata_rva;
        sections[nsec].vsize = l->rdata_size;
        sections[nsec].raw_size = rdata_raw;
        sections[nsec].characteristics = 0x40000040u;
        sections[nsec].data = l->rdata;
        ++nsec;
    }
    if (l->data_size > 0) {
        sections[nsec].name = ".data";
        sections[nsec].rva = l->data_rva;
        sections[nsec].vsize = l->data_size;
        sections[nsec].raw_size = data_raw;
        sections[nsec].characteristics = 0xC0000040u;
        sections[nsec].data = l->data;
        ++nsec;
    }
    if (l->bss_size > 0) {
        sections[nsec].name = ".bss";
        sections[nsec].rva = l->bss_rva;
        sections[nsec].vsize = l->bss_size;
        sections[nsec].raw_size = 0;
        sections[nsec].raw_ptr = 0;
        sections[nsec].characteristics = 0xC0000080u;
        sections[nsec].data = NULL;
        ++nsec;
    }

    header_end += nsec * 40u;
    headers_size = align_up(header_end, PE_FILE_ALIGN);
    text_off = headers_size;
    rdata_off = text_off + text_raw;
    data_off = rdata_off + rdata_raw;
    for (i = 0; i < nsec; ++i) {
        if (strcmp(sections[i].name, ".text") == 0) sections[i].raw_ptr = text_off;
        else if (strcmp(sections[i].name, ".rdata") == 0) sections[i].raw_ptr = rdata_off;
        else if (strcmp(sections[i].name, ".data") == 0) sections[i].raw_ptr = data_off;
        else sections[i].raw_ptr = 0;
        /* A section with no file bytes must not claim a raw file offset. */
        if (sections[i].raw_size == 0) {
            sections[i].raw_ptr = 0;
        }
    }
    image_size = align_up(l->image_size, PE_SECTION_ALIGN);

    headers = (unsigned char *)ess_malloc(headers_size);
    memset(headers, 0, headers_size);

    headers[0] = 'M';
    headers[1] = 'Z';
    wr32(headers + 0x3C, 0x40);
    headers[0x40] = 'P';
    headers[0x41] = 'E';
    headers[0x42] = 0;
    headers[0x43] = 0;

    coff = headers + 0x44;
    wr16(coff + 0, (uint16_t)machine);
    wr16(coff + 2, (uint16_t)nsec);
    wr32(coff + 4, 0);              /* TimeDateStamp */
    wr32(coff + 8, 0);              /* PointerToSymbolTable */
    wr32(coff + 12, 0);             /* NumberOfSymbols */
    wr16(coff + 16, (uint16_t)opt_size);
    wr16(coff + 18, (uint16_t)characteristics);

    opt = coff + 20;
    if (l->is64) {
        wr16(opt + 0, 0x20B);
        opt[2] = 1;
        opt[3] = 0;
        wr32(opt + 4, text_raw);                 /* SizeOfCode */
        wr32(opt + 8, rdata_raw + data_raw);     /* SizeOfInitializedData */
        wr32(opt + 12, l->bss_size);             /* SizeOfUninitializedData */
        wr32(opt + 16, entry_rva);
        wr32(opt + 20, l->text_rva);             /* BaseOfCode */
        wr64(opt + 24, image_base64);
        wr32(opt + 32, PE_SECTION_ALIGN);
        wr32(opt + 36, PE_FILE_ALIGN);
        wr16(opt + 40, 5);              /* MajorOperatingSystemVersion */
        wr16(opt + 42, 2);              /* MinorOperatingSystemVersion */
        wr16(opt + 44, 0);
        wr16(opt + 46, 0);
        wr16(opt + 48, 5);              /* MajorSubsystemVersion */
        wr16(opt + 50, 2);              /* MinorSubsystemVersion */
        wr32(opt + 52, 0);
        wr32(opt + 56, image_size);
        wr32(opt + 60, headers_size);
        wr32(opt + 64, 0);
        wr16(opt + 68, 3);
        wr16(opt + 70, 0);
        wr64(opt + 72, 0x100000ull);
        wr64(opt + 80, 0x1000ull);
        wr64(opt + 88, 0x100000ull);
        wr64(opt + 96, 0x1000ull);
        wr32(opt + 104, 0);
        wr32(opt + 108, 16);
        dirs = opt + 112;
    } else {
        wr16(opt + 0, 0x10B);
        opt[2] = 1;
        opt[3] = 0;
        wr32(opt + 4, text_raw);
        wr32(opt + 8, rdata_raw + data_raw);
        wr32(opt + 12, l->bss_size);
        wr32(opt + 16, entry_rva);
        wr32(opt + 20, l->text_rva);
        wr32(opt + 24, l->data_rva);
        wr32(opt + 28, image_base32);
        wr32(opt + 32, PE_SECTION_ALIGN);
        wr32(opt + 36, PE_FILE_ALIGN);
        wr16(opt + 40, 5);              /* MajorOperatingSystemVersion */
        wr16(opt + 42, 1);              /* MinorOperatingSystemVersion */
        wr16(opt + 44, 0);
        wr16(opt + 46, 0);
        wr16(opt + 48, 5);              /* MajorSubsystemVersion */
        wr16(opt + 50, 1);              /* MinorSubsystemVersion */
        wr32(opt + 52, 0);
        wr32(opt + 56, image_size);
        wr32(opt + 60, headers_size);
        wr32(opt + 64, 0);
        wr16(opt + 68, 3);
        wr16(opt + 70, 0);
        wr32(opt + 72, 0x100000u);
        wr32(opt + 76, 0x1000u);
        wr32(opt + 80, 0x100000u);
        wr32(opt + 84, 0x1000u);
        wr32(opt + 88, 0);
        wr32(opt + 92, 16);
        dirs = opt + 96;
    }
    if (l->import_rva != 0) {
        wr32(dirs + 1 * 8, l->import_rva);
        wr32(dirs + 1 * 8 + 4, 40);
        wr32(dirs + 12 * 8, l->iat_rva);
        wr32(dirs + 12 * 8 + 4, l->iat_size);
    }

    for (i = 0; i < nsec; ++i) {
        write_section_header(opt + opt_size + i * 40u, &sections[i]);
    }

    file = fopen(path, "wb");
    if (file == NULL) {
        free(headers);
        link_error(err, err_size, "cannot create '%s'", path);
        return 0;
    }
    if (fwrite(headers, 1, headers_size, file) != headers_size) {
        fclose(file);
        free(headers);
        link_error(err, err_size, "cannot write '%s'", path);
        return 0;
    }
    free(headers);

    for (i = 0; i < nsec; ++i) {
        uint32_t written = 0;
        if (sections[i].data == NULL || sections[i].raw_size == 0) {
            continue;
        }
        if (sections[i].vsize > 0 &&
            fwrite(sections[i].data, 1, sections[i].vsize, file) != sections[i].vsize) {
            fclose(file);
            link_error(err, err_size, "cannot write section '%s'", sections[i].name);
            return 0;
        }
        written = sections[i].vsize;
        while (written < sections[i].raw_size) {
            unsigned char zero = 0;
            if (fwrite(&zero, 1, 1, file) != 1) {
                fclose(file);
                link_error(err, err_size, "cannot pad section '%s'", sections[i].name);
                return 0;
            }
            ++written;
        }
    }
    if (fclose(file) != 0) {
        link_error(err, err_size, "cannot finish '%s'", path);
        return 0;
    }
    return 1;
}

/* ---------------- entry point ---------------- */

static int find_entry(const PeLink *l, uint32_t *entry_va,
                      char *err, size_t err_size)
{
    static const char *const names64[] = { "_start", "main", "_main", "start" };
    static const char *const names32[] = { "_main", "main", "_start", "start" };
    const char *const *names = l->is64 ? names64 : names32;
    size_t count = l->is64 ? sizeof(names64) / sizeof(names64[0])
                          : sizeof(names32) / sizeof(names32[0]);
    size_t n;
    uint32_t i;

    for (n = 0; n < count; ++n) {
        for (i = 0; i < l->symbol_count; ++i) {
            const CoffSymbol *s = &l->symbols[i];
            if (s->section > 0 && strcmp(s->name, names[n]) == 0) {
                const CoffSection *sec = &l->sections[(uint32_t)s->section - 1u];
                *entry_va = class_base(l, sec->cls) + sec->out_offset + s->value;
                return 1;
            }
        }
    }
    link_error(err, err_size, "no entry symbol (_start/_main/main) in object");
    return 0;
}

int pe_link_coff(const char *obj_path, const char *exe_path, int is_64,
                 char *err, size_t err_size)
{
    PeLink *l = (PeLink *)ess_malloc(sizeof(*l));
    uint32_t entry_va = 0;
    int ok = 0;

    memset(l, 0, sizeof(*l));
    l->is64 = is_64 != 0;
    if (err_size > 0) {
        err[0] = '\0';
    }

    if (!read_object_file(l, obj_path, err, err_size) ||
        !parse_coff(l, err, err_size) ||
        !collect_imports(l, err, err_size) ||
        !layout_image(l) ||
        !materialize(l) ||
        !apply_relocations(l, err, err_size) ||
        !find_entry(l, &entry_va, err, err_size) ||
        !write_pe(l, exe_path, entry_va, err, err_size)) {
        goto done;
    }
    ok = 1;

done:
    free(l->text);
    free(l->rdata);
    free(l->data);
    free(l->file);
    free(l);
    return ok;
}
