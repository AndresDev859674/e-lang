#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
/* XSI extensions: glibc guards realpath() behind _XOPEN_SOURCE. */
#define _XOPEN_SOURCE 700
#endif

#include "analyzer.h"
#include "ast.h"
#include "build.h"
#include "bytecode.h"
#include "codegen_bytecode.h"
#include "codegen_mips.h"
#include "codegen_ppc.h"
#include "codegen_x86_64.h"
#include "common.h"
#include "direct_run.h"
#include "emit_x86_64_bin.h"
#include "lexer.h"
#include "parser.h"
#include "platform.h"
#include "platform_internal.h"
#include "target.h"
#include "toolchain.h"
#include "vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

static void usage(FILE *stream)
{
    fprintf(stream,
            "usage: essc <input.ess> [-o output] "
            "[--target=x86_64-linux|x86_64-freestanding|x86_32|x86_16|arm32|riscv64|win32|win64|mips32|mips64|ppc32|ppc64] "
            "[--endian=little|big] [--org=addr] [--boot] "
            "[--linker=builtin|zig|ld] [-l<lib>] [-L<path>] "
            "[--emit-asm | --emit-bytecode | --vm] [--test] "
            "[-nn | --no-nasm] [-dr | --direct-run [-- args...]] "
            "[experimental: x86_64-linux, win64, win32]\n"
            "       essc build [-f build.ess]\n");
}

static int select_linker(const char *name)
{
    if (strcmp(name, "builtin") == 0) {
        ess_linker_select(ESS_LINKER_BUILTIN);
        return 1;
    }
    if (strcmp(name, "zig") == 0) {
        ess_linker_select(ESS_LINKER_ZIG);
        return 1;
    }
    if (strcmp(name, "ld") == 0) {
        ess_linker_select(ESS_LINKER_LD);
        return 1;
    }
    fprintf(stderr, "essc: unknown linker '%s' (use builtin, zig, or ld)\n", name);
    return 0;
}

static char *read_source(const char *path, size_t *out_length)
{
    FILE *file = fopen(path, "rb");
    char *source;
    long length;

    if (file == NULL) {
        fprintf(stderr, "essc: cannot open '%s'\n", path);
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) < 0 ||
        fseek(file, 0, SEEK_SET) != 0) {
        fprintf(stderr, "essc: cannot determine size of '%s'\n", path);
        fclose(file);
        return NULL;
    }
    source = (char *)ess_malloc((size_t)length + 1);
    if (fread(source, 1, (size_t)length, file) != (size_t)length) {
        fprintf(stderr, "essc: cannot read '%s'\n", path);
        free(source);
        fclose(file);
        return NULL;
    }
    source[length] = '\0';
    fclose(file);
    *out_length = (size_t)length;
    return source;
}

static char *default_output(const char *input, const char *extension)
{
    size_t length = strlen(input);
    size_t stem = length >= 4 ? length - 4 : length;
    size_t size = stem + strlen(extension) + 1;
    char *result;

    if (length < 4 || strcmp(input + length - 4, ".ess") != 0) {
        return NULL;
    }
    result = (char *)ess_malloc(size);
    memcpy(result, input, stem);
    memcpy(result + stem, extension, strlen(extension) + 1);
    return result;
}

static char *with_suffix(const char *path, const char *suffix)
{
    size_t length = strlen(path) + strlen(suffix) + 1;
    char *result = (char *)ess_malloc(length);
    snprintf(result, length, "%s%s", path, suffix);
    return result;
}

#if !defined(_WIN32)
/* Assembly is buffered in memory so -dr never touches the file system. */
static char *generate_asm_text(const EssTarget *target, const Program *program,
                               long *out_length, char *err, size_t err_size)
{
    char *buffer = NULL;
    size_t buffer_length = 0;
    FILE *stream = open_memstream(&buffer, &buffer_length);
    char *asm_text;

    if (stream == NULL) {
        snprintf(err, err_size, "cannot create a temporary assembly stream");
        return NULL;
    }
    if (!target->codegen(stream, program, err, err_size)) {
        fclose(stream);
        free(buffer);
        return NULL;
    }
    if (fclose(stream) != 0) {
        free(buffer);
        snprintf(err, err_size, "cannot read the temporary assembly stream");
        return NULL;
    }
    asm_text = (char *)ess_malloc(buffer_length + 1);
    memcpy(asm_text, buffer, buffer_length);
    asm_text[buffer_length] = '\0';
    free(buffer);
    *out_length = (long)buffer_length;
    return asm_text;
}
#else
static char *generate_asm_text(const EssTarget *target, const Program *program,
                               long *out_length, char *err, size_t err_size)
{
    FILE *tmp = tmpfile();
    char *asm_text = NULL;
    long asm_len;

    if (tmp == NULL) {
        snprintf(err, err_size, "cannot create a temporary assembly stream");
        return NULL;
    }
    if (!target->codegen(tmp, program, err, err_size)) {
        fclose(tmp);
        return NULL;
    }
    if (fflush(tmp) != 0 || fseek(tmp, 0, SEEK_END) != 0 ||
        (asm_len = ftell(tmp)) < 0 || fseek(tmp, 0, SEEK_SET) != 0) {
        snprintf(err, err_size, "cannot read the temporary assembly stream");
        fclose(tmp);
        return NULL;
    }
    asm_text = (char *)ess_malloc((size_t)asm_len + 1);
    if (fread(asm_text, 1, (size_t)asm_len, tmp) != (size_t)asm_len) {
        snprintf(err, err_size, "cannot read the temporary assembly stream");
        free(asm_text);
        fclose(tmp);
        return NULL;
    }
    asm_text[asm_len] = '\0';
    fclose(tmp);
    *out_length = asm_len;
    return asm_text;
}
#endif

#if !defined(_WIN32)
/* Resolves `argv0` through PATH, for hosts without /proc (macOS, BSD) when
 * the compiler is invoked as `essc` rather than `./essc`. Writes the
 * absolute path into `out` and returns 1 on success. */
static int resolve_on_path(const char *argv0, char *out, size_t out_size)
{
    const char *search = getenv("PATH");
    char candidate[4096];
    char resolved[4096];
    int done = 0;

    if (argv0 == NULL || argv0[0] == '\0' || search == NULL) {
        return 0;
    }
    while (!done && *search != '\0') {
        const char *sep = strchr(search, ':');
        size_t dir_len = (sep != NULL) ? (size_t)(sep - search) : strlen(search);
        int n;

        if (dir_len == 0) {
            /* An empty PATH entry means the working directory. */
            n = snprintf(candidate, sizeof(candidate), "%s", argv0);
        } else {
            n = snprintf(candidate, sizeof(candidate), "%.*s/%s",
                         (int)dir_len, search, argv0);
        }
        if (n > 0 && n < (int)sizeof(candidate) &&
            realpath(candidate, resolved) != NULL) {
            n = snprintf(out, out_size, "%s", resolved);
            done = (n > 0 && n < (int)out_size);
        }
        search = (sep != NULL) ? sep + 1 : search + strlen(search);
    }
    return done;
}
#endif

/* Directory that contains this executable, used as the last-resort search
 * root for `use` paths so `use "lib/hash.ess"` resolves whatever the current
 * working directory is. Writes a NUL-terminated path with no trailing
 * separator and returns 1 on success. */
static int executable_dir(char *out, size_t out_size, const char *argv0)
{
    char path[4096];
    char *slash;
    size_t len;

    if (out_size == 0) {
        return 0;
    }
    out[0] = '\0';

#if defined(_WIN32)
    (void)argv0;
    len = (size_t)GetModuleFileNameA(NULL, path, (DWORD)sizeof(path));
    if (len == 0 || len >= sizeof(path)) {
        return 0;
    }
#else
    {
        ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);
        if (n > 0 && (size_t)n < sizeof(path)) {
            path[n] = '\0';
        } else if (argv0 != NULL && strchr(argv0, '/') != NULL) {
            if (realpath(argv0, path) == NULL) {
                return 0;
            }
        } else if (!resolve_on_path(argv0, path, sizeof(path))) {
            return 0;
        }
    }
#endif

    slash = strrchr(path, '/');
#if defined(_WIN32)
    {
        char *back = strrchr(path, '\\');
        if (back != NULL && (slash == NULL || back > slash)) {
            slash = back;
        }
    }
#endif
    if (slash == NULL) {
        return 0;
    }
    if (slash == path) {
        path[1] = '\0'; /* keep the filesystem root separator */
    } else {
        *slash = '\0';
    }
    len = strlen(path);
    if (len + 1 > out_size) {
        return 0;
    }
    memcpy(out, path, len + 1);
    return 1;
}

/* 1 when `dir` holds the bundled `lib/` modules. */
static int has_modules(const char *dir)
{
    char probe[4096];
    FILE *file;

    if (snprintf(probe, sizeof(probe), "%s/lib/hash.ess", dir) >= (int)sizeof(probe)) {
        return 0;
    }
    file = fopen(probe, "rb");
    if (file == NULL) {
        return 0;
    }
    fclose(file);
    return 1;
}

/* Root under which `use` paths are resolved as a last resort. Portable
 * layouts keep `lib/` next to the executable; prefix installs keep it under
 * <prefix>/share/e-lang/ with the binary in <prefix>/bin/. */
static void module_search_root(const char *exe_dir, char *out, size_t out_size)
{
    if (has_modules(exe_dir)) {
        snprintf(out, out_size, "%s", exe_dir);
        return;
    }
    if (snprintf(out, out_size, "%s/../share/e-lang", exe_dir) >= (int)out_size) {
        snprintf(out, out_size, "%s", exe_dir);
    }
}

int main(int argc, char **argv)
{
    const char *input = NULL;
    const char *output_option = NULL;
    int keep_asm = 0;
    int emit_bytecode = 0;
    int vm_mode = 0;
    int no_nasm = 0;
    int direct_run = 0;
    int test_mode = 0;
    int program_arg_start = argc;
    int endian_explicit = 0;
    int default_endian = ENDIAN_LITTLE;
    const char *target_name = platform_default_target_name();
    const EssTarget *target;
    unsigned load_origin = 0;
    int boot_sector = 0;
    char *source;
    char *output;
    char *asm_path;
    char *obj_path;
    size_t source_length;
    int i;
    char err[256];
    TokenList tokens;
    Program *program = NULL;
    FILE *asm_file;
    int linked;
    char lib_dir[4096];
    char lib_root[4096];

    /* Make `use "lib/..."` work from any working directory. */
    if (executable_dir(lib_dir, sizeof(lib_dir), argc > 0 ? argv[0] : NULL)) {
        module_search_root(lib_dir, lib_root, sizeof(lib_root));
        parser_set_lib_dir(lib_root);
    }

    if (argc >= 2 && strcmp(argv[1], "build") == 0) {
        return build_run(argv[0], argc - 2, argv + 2);
    }

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            if (input == NULL) {
                if (++i >= argc) {
                    break;
                }
                input = argv[i];
                if (direct_run) {
                    program_arg_start = i + 1;
                    break;
                }
            } else if (direct_run) {
                /* Separator right after the input file: drop it and keep
                 * forwarding everything that follows to the program. */
                continue;
            }
            if (i + 1 < argc) {
                fprintf(stderr, "essc: too many input files\n");
                usage(stderr);
                return 1;
            }
            break;
        }
        if (direct_run && input != NULL) {
            /* Past the input file every argument belongs to the program. */
            program_arg_start = i;
            break;
        }
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(stdout);
            return 0;
        }
        if (strcmp(argv[i], "-dr") == 0 ||
            strcmp(argv[i], "--direct-run") == 0) {
            direct_run = 1;
        } else if (strcmp(argv[i], "--emit-asm") == 0) {
            keep_asm = 1;
        } else if (strcmp(argv[i], "-nn") == 0 ||
                   strcmp(argv[i], "--no-nasm") == 0) {
            no_nasm = 1;
        } else if (strcmp(argv[i], "--emit-bytecode") == 0) {
            emit_bytecode = 1;
        } else if (strcmp(argv[i], "--vm") == 0) {
            vm_mode = 1;
        } else if (strcmp(argv[i], "--test") == 0) {
            test_mode = 1;
        } else if (strcmp(argv[i], "--boot") == 0) {
            boot_sector = 1;
        } else if (strncmp(argv[i], "--linker=", 9) == 0) {
            if (!select_linker(argv[i] + 9)) {
                return 1;
            }
        } else if (strcmp(argv[i], "--linker") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "essc: --linker needs builtin, zig, or ld\n");
                return 1;
            }
            if (!select_linker(argv[i])) {
                return 1;
            }
        } else if (strncmp(argv[i], "-l", 2) == 0 && argv[i][2] != '\0') {
            ess_add_link_library(argv[i] + 2);
        } else if (strcmp(argv[i], "-l") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "essc: -l needs a library name\n");
                return 1;
            }
            ess_add_link_library(argv[i]);
        } else if (strncmp(argv[i], "-L", 2) == 0 && argv[i][2] != '\0') {
            ess_add_link_path(argv[i] + 2);
        } else if (strcmp(argv[i], "-L") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "essc: -L needs a search path\n");
                return 1;
            }
            ess_add_link_path(argv[i]);
        } else if (strncmp(argv[i], "--target=", 9) == 0) {
            target_name = argv[i] + 9;
        } else if (strcmp(argv[i], "--target") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "essc: --target needs a target name\n");
                return 1;
            }
            target_name = argv[i];
        } else if (strncmp(argv[i], "--org=", 6) == 0) {
            char *end = NULL;
            unsigned long value = strtoul(argv[i] + 6, &end, 0);
            if (end == argv[i] + 6 || *end != '\0' || value > 0xFFFF) {
                fprintf(stderr, "essc: invalid load address '%s'\n", argv[i] + 6);
                return 1;
            }
            load_origin = (unsigned)value;
        } else if (strcmp(argv[i], "--endian=little") == 0) {
            default_endian = ENDIAN_LITTLE;
            endian_explicit = 1;
        } else if (strcmp(argv[i], "--endian=big") == 0) {
            default_endian = ENDIAN_BIG;
            endian_explicit = 1;
        } else if (strcmp(argv[i], "--endian") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "essc: --endian needs 'little' or 'big'\n");
                return 1;
            }
            if (strcmp(argv[i], "little") == 0) {
                default_endian = ENDIAN_LITTLE;
            } else if (strcmp(argv[i], "big") == 0) {
                default_endian = ENDIAN_BIG;
            } else {
                fprintf(stderr, "essc: unknown endian '%s'\n", argv[i]);
                return 1;
            }
            endian_explicit = 1;
        } else if (strcmp(argv[i], "-o") == 0) {
            if (++i >= argc) {
                usage(stderr);
                return 1;
            }
            output_option = argv[i];
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(stderr, "essc: unknown option '%s'\n", argv[i]);
            usage(stderr);
            return 1;
        } else if (input == NULL) {
            input = argv[i];
        } else {
            fprintf(stderr, "essc: too many input files\n");
            usage(stderr);
            return 1;
        }
    }

    if (direct_run &&
        (keep_asm || emit_bytecode || vm_mode || output_option != NULL)) {
        fprintf(stderr,
                "essc: -dr/--direct-run cannot be combined with --emit-asm, "
                "--emit-bytecode, --vm, or -o\n");
        return 1;
    }
    if (input == NULL) {
        usage(stderr);
        return 1;
    }
    if (strlen(input) < 4 || strcmp(input + strlen(input) - 4, ".ess") != 0) {
        fprintf(stderr, "essc: input must be a .ess file ('%s')\n", input);
        return 1;
    }

    target = target_lookup(target_name);
    if (target == NULL) {
        fprintf(stderr, "essc: unknown target '%s'\n", target_name);
        return 1;
    }
    if (no_nasm && !target_supports_no_nasm(target)) {
        fprintf(stderr, "essc: -nn is only supported for x86_64-linux and win64\n");
        return 1;
    }
    if (direct_run && !direct_run_target_supported(target)) {
        fprintf(stderr,
                "essc: direct-run is not supported for target '%s' on this host\n",
                target->name);
        return 1;
    }
    if (!endian_explicit) {
        default_endian = target->little_endian ? ENDIAN_LITTLE : ENDIAN_BIG;
    }
    if (load_origin == 0) {
        load_origin = boot_sector ? 0x7C00u : 0x100u;
    }
    platform_x86_16_set_config(load_origin, boot_sector);
    platform_set_target(target->id);
    codegen_x86_64_set_ms_abi(target->id == ESS_TARGET_WIN64);
    codegen_mips_set_little_endian(target->little_endian);
    codegen_ppc_set_little_endian(target->little_endian);
    analyzer_set_target(target->name, target->registers, target->register_count);
    analyzer_set_slot_bytes((size_t)target_slot_bytes(target));

    if (direct_run) {
        output = NULL;
    } else {
        output = output_option != NULL
            ? ess_strndup(output_option, strlen(output_option))
            : default_output(input, emit_bytecode ? ".essb" : "");
        if (output == NULL) {
            fprintf(stderr, "essc: cannot derive an output name from '%s'\n", input);
            return 1;
        }
        if (!emit_bytecode && !vm_mode &&
            (target->id == ESS_TARGET_WIN32 || target->id == ESS_TARGET_WIN64)) {
            size_t out_len = strlen(output);
            int has_exe = out_len >= 4 && strcmp(output + out_len - 4, ".exe") == 0;
            if (!has_exe) {
                char *with_exe = (char *)ess_malloc(out_len + 5);
                memcpy(with_exe, output, out_len);
                memcpy(with_exe + out_len, ".exe", 5);
                free(output);
                output = with_exe;
            }
        }
    }

    source = read_source(input, &source_length);
    if (source == NULL) {
        free(output);
        return 1;
    }
    (void)source_length;

    if (!lexer_tokenize(source, &tokens, err, sizeof(err))) {
        fprintf(stderr, "essc: %s: %s\n", input, err);
        goto fail;
    }
    if (!parser_parse_file(tokens.items, tokens.count, input, &program,
                           err, sizeof(err))) {
        fprintf(stderr, "essc: %s: %s\n", input, err);
        goto fail;
    }
    program->default_endian = default_endian;
    if (test_mode) {
        size_t t;
        size_t test_count = 0;

        for (t = 0; t < program->function_count; ++t) {
            if (program->functions[t].is_test) {
                ++test_count;
            }
        }
        if (test_count == 0) {
            fprintf(stderr, "essc: --test: no test blocks in '%s'\n", input);
            goto fail;
        }
        /* Replace any user main with the runner; test blocks stay. */
        parser_build_test_runner(program);
    } else {
        /* Normal builds never see the test blocks: no analysis, no code. */
        ast_strip_tests(program);
    }
    if (!analyzer_analyze(program, err, sizeof(err))) {
        fprintf(stderr, "essc: %s: %s\n", input, err);
        goto fail;
    }

    if (direct_run) {
        long asm_len = 0;
        char *asm_text = generate_asm_text(target, program, &asm_len,
                                           err, sizeof(err));
        int child_status = 0;
        int ok = 0;

        if (asm_text == NULL) {
            fprintf(stderr, "essc: %s\n", err);
        } else {
            ok = direct_run_execute(target, asm_text, (size_t)asm_len, input,
                                    argc - program_arg_start,
                                    argv + program_arg_start,
                                    &child_status, err, sizeof(err));
            if (!ok) {
                fprintf(stderr, "essc: %s\n", err);
            }
            free(asm_text);
        }
        if (!ok) {
            goto fail;
        }
        ast_free_program(program);
        lexer_free(&tokens);
        free(source);
        free(output);
        return child_status;
    }

    if (vm_mode || emit_bytecode) {
        Bytecode bc;
        int status = 0;

        if (emit_bytecode && !ensure_parent_dir(output, err, sizeof(err))) {
            fprintf(stderr, "essc: %s\n", err);
            goto fail;
        }
        bytecode_new(&bc);
        if (!codegen_bytecode(&bc, program, err, sizeof(err))) {
            fprintf(stderr, "essc: %s\n", err);
            bytecode_free(&bc);
            goto fail;
        }
        if (emit_bytecode && !bytecode_write(&bc, output, err, sizeof(err))) {
            fprintf(stderr, "essc: %s\n", err);
            bytecode_free(&bc);
            goto fail;
        }
        if (vm_mode && !vm_run(&bc, &status, err, sizeof(err))) {
            fprintf(stderr, "essc: %s\n", err);
            bytecode_free(&bc);
            goto fail;
        }
        bytecode_free(&bc);
        ast_free_program(program);
        lexer_free(&tokens);
        free(source);
        free(output);
        return status;
    }

    /* Every artifact below (.asm, .o, the linked program) lands next to
     * `output`, whose parent directory may not exist yet. Direct-run returns
     * above and never reaches this point, so it stays free of disk writes. */
    if (!ensure_parent_dir(output, err, sizeof(err))) {
        fprintf(stderr, "essc: %s\n", err);
        goto fail;
    }
    asm_path = with_suffix(output, ".asm");
    obj_path = with_suffix(output, ".o");
    if (no_nasm) {
        long asm_len = 0;
        char *asm_text = generate_asm_text(target, program, &asm_len,
                                           err, sizeof(err));
        int ok = 0;

        if (asm_text == NULL) {
            fprintf(stderr, "essc: %s\n", err);
        } else {
            if (keep_asm) {
                FILE *asm_out = fopen(asm_path, "w");
                if (asm_out != NULL) {
                    fwrite(asm_text, 1, (size_t)asm_len, asm_out);
                    fclose(asm_out);
                }
            }
            if (!emit_x86_64_bin(asm_text, output,
                                 target->id == ESS_TARGET_WIN64,
                                 err, sizeof(err))) {
                fprintf(stderr, "essc: %s\n", err);
            } else {
                ok = 1;
            }
            free(asm_text);
        }
        free(obj_path);
        free(asm_path);
        if (!ok) {
            goto fail;
        }
        ast_free_program(program);
        lexer_free(&tokens);
        free(source);
        free(output);
        return 0;
    }
    asm_file = fopen(asm_path, "w");
    if (asm_file == NULL) {
        fprintf(stderr, "essc: cannot write '%s'\n", asm_path);
        free(obj_path);
        free(asm_path);
        goto fail;
    }
    if (!target->codegen(asm_file, program, err, sizeof(err))) {
        fprintf(stderr, "essc: %s\n", err);
        fclose(asm_file);
        free(obj_path);
        free(asm_path);
        goto fail;
    }
    if (fclose(asm_file) != 0) {
        fprintf(stderr, "essc: cannot write '%s'\n", asm_path);
        free(obj_path);
        free(asm_path);
        goto fail;
    }

    linked = platform_assemble_and_link(asm_path, obj_path, output);
    if (linked) {
        if (!keep_asm) {
            remove(asm_path);
        }
        remove(obj_path);
    } else {
        fprintf(stderr, "essc: generated assembly kept at '%s' for debugging\n", asm_path);
    }
    free(obj_path);
    free(asm_path);

    if (!linked) {
        goto fail;
    }

    ast_free_program(program);
    lexer_free(&tokens);
    free(source);
    free(output);
    return 0;

fail:
    if (program != NULL) {
        ast_free_program(program);
    }
    lexer_free(&tokens);
    free(source);
    free(output);
    return 1;
}
