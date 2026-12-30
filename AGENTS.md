# AGENTS.md — E// (e-lang) contributor and agent guide

This file is the entry point for AI coding agents and new contributors working in
this repository. Read it before editing code. The repository also ships focused
skills under `.agents/skills/*/SKILL.md`; load the one that matches your task.

---

## 1. OpenCode / Codespaces onboarding

### Tool bootstrap

The compiler is hosted C99 and emits target assembly assembled by NASM or GNU
`as`/`ld`. In a fresh OpenCode or GitHub Codespaces container install the minimum
toolchain first:

```console
sudo apt-get update && sudo apt-get install -y build-essential nasm binutils python3
```

Optional, only needed for cross-target and runtime verification (`make test-cross`,
`make test-advanced`): `gcc-arm-none-eabi`, `gcc-riscv64-unknown-elf` or
`binutils-riscv64-linux-gnu`, `binutils-mips-linux-gnu` /
`binutils-mips64-linux-gnuabi64`, `binutils-powerpc-linux-gnu` /
`binutils-powerpc64-linux-gnu`, `gcc-mingw-w64-i686`, `gcc-mingw-w64-x86-64`,
`nsis`, `qemu-system-arm`, `qemu-system-riscv64`, `qemu-system-i386`,
`qemu-mips`, `qemu-mips64`, `qemu-ppc`, `qemu-ppc64`, and `wine`. The cross
test targets skip unavailable toolchains gracefully and print a notice.

### Skill discovery

The repository encodes task-specific workflows in `.agents/skills/`:

| Skill | Path | Use when |
| --- | --- | --- |
| Add a language feature | `.agents/skills/add-language-feature/SKILL.md` | Touching lexer, parser, AST, analyzer, VM, or any native backend |
| ABI and backends | `.agents/skills/abi-and-backends/SKILL.md` | Calling conventions, registers, frames, syscalls, endianness, platform layers, new targets |
| Windows PE and NSIS | `.agents/skills/windows-pe-and-nsis/SKILL.md` | PE/COFF linker, kernel32 imports, Windows ABI helpers, installer theming, installer BMP/ICO assets |
| Release and packaging | `.agents/skills/release-and-packaging/SKILL.md` | Release notes, version bumps, README badges, Nix/Flake packaging, AUR `essc-git`, CI artifacts |

Skills use YAML frontmatter with `name` and `description`; keep that frontmatter
valid if you edit a skill. Read the whole skill before starting a task in its
area, and follow its verification checklist.

### Fast feedback loop

```console
make clean && make            # build ./essc and ./essvm
./essc examples/hello.ess -o build/hello && ./build/hello
make test                     # core suite: language, apps, VM, bootstrap, -nn, direct-run, PE shapes, lib vectors
make test-lib                 # bundled lib/hash.ess + lib/crypto.ess RFC/NIST vectors
make test-unit                # essc --test runner, failing assert, test stripping
make test-cross               # all 12 targets / cross-toolchain checks (optional deps)
make test-no-nasm             # only the in-process x86-64/PE writer (-nn)
make test-direct-run          # direct-run (memfd/temp exe, argv forwarding, fallback, shebang)
make test-advanced            # endianness, ELF reader, benchmark, TCP echo
make bootstrap                # stage1 -> stage2 -> examples/hello.ess
```

For a quick diagnostic while iterating, compile a single example with
`--emit-asm` (keeps `<output>.asm`) and inspect the generated assembly before
running the full suite. Never leave the tree with warnings or failing tests.

---

## 2. Project vision and non-negotiable constraints

E// (`.ess`) is a lightweight, universal systems language: one explicit hybrid
language with `@low` hardware control and `@high` session ergonomics, compiled by
a small strict-C99 reference compiler with no hidden runtime in generated
programs.

Hard constraints for every change:

1. **Strict C99, zero warnings.** Sources are compiled with
   `-std=c99 -Wall -Wextra -pedantic` (see `Makefile`). No GNU extensions in the
   compiler, no warnings introduced, and keep generated code warning-free where
   the assembler reports diagnostics. Use the C99 integer types from
   `<stdint.h>` and explicit casts.
2. **No libc, no runtime, no hidden allocator in emitted programs.** Generated
   executables talk to the kernel/firmware/Win32 directly. Platform helpers are
   emitted inline by `src/platform/platform_*.c`; do not add a C runtime, CRT,
   or external library dependency to generated binaries. E// `extern fn` and
   `-l`/`-L` are opt-in user features, not part of the baseline runtime.
3. **Deterministic memory.** Memory lives in `arena`/`alloc` or `session`
   scopes, is transferred with explicit `move`, and is released at scope exit.
   Do not introduce GC, reference counting, hidden allocation, or borrow
   inference.
4. **Explicit hybrid boundary.** `@low` is the default; `@high` features (`str`,
   `vec<T>`, sessions) are checked by the analyzer and rejected in `@low`.
   Keep `--target` backends honest about which features they support with clear
   one-line diagnostics, never silent miscompilation.
5. **Anti-AI-slop discipline.**
   - Make the smallest coherent change that fits the existing architecture.
   - No speculative frameworks, no dead code, no TODO litter, no renamed
     symbols for style alone, no bulk reformatting of untouched files.
   - No new build-system or language dependencies in the compiler.
   - Every behavioral change gets a test or example update, and docs under
     `docs/` are updated when the language/CLI/behavior changes.
   - Match existing style: 4-space indentation, braces on the next line for
     functions, K&R-style braces for control flow, `snprintf`-checked buffers,
     explicit error strings propagated through `err`/`err_size`, and
     `malloc`-checked allocation helpers in `src/common.c`.
   - Comments explain intent or invariants; do not narrate obvious code or
     leave "AI-generated" markers.
6. **Truth in documentation.** `README.md` and `docs/*.rst` describe what the
   current code does. When code and docs disagree, fix the docs in the same
   change (some older chapters lag behind newer features such as functions,
   structs, arrays, `extern fn`, and `-nn`; prefer current source plus tests).

---

## 3. Repository architecture map

```text
.
├── Makefile                  # build, test, cross-test, bootstrap targets; CFLAGS
├── README.md                 # user-facing overview, CLI, layout, badges
├── default.nix / flake.nix   # Nix package, flake apps and devShell
├── .agents/skills/           # agent task skills (this guide's companions)
├── .github/workflows/        # CI matrix, Windows packaging/installers, release deploy
├── .drone.yml                # self-hosted Gitea/Forgejo CI mirror
├── src/                      # strict C99 reference compiler + VM
│   ├── main.c                # CLI parsing, target selection, compile pipeline
│   ├── build.c / build.h     # `essc build` interpreter for build.ess manifests
│   ├── common.c / common.h   # checked allocation, string/vec helpers
│   ├── target.c / target.h   # 12-target table: pointer width, endian, registers, codegen
│   ├── frontend/
│   │   ├── lexer.c           # tokens, literals, // and /* */ comments, line tracking
│   │   ├── parser.c          # grammar, types, expressions, statements, @endian, use
│   │   ├── ast.h / ast.c     # AST nodes, types, traversal, teardown
│   │   └── analyzer.c        # symbols/scopes, slots, ownership, arenas, sessions, arity
│   ├── codegen/
│   │   ├── codegen_x86_64.c  # x86-64 NASM (x86_64-linux, x86_64-freestanding, win64 MS ABI)
│   │   ├── codegen_x86_32.c  # x86-32 NASM (x86_32, win32)
│   │   ├── codegen_x86_16.c  # 16-bit real-mode flat binary (.COM / boot sector)
│   │   ├── codegen_arm32.c   # ARMv7 AAPCS, GAS, PL011 output
│   │   ├── codegen_riscv64.c # RV64, GAS, NS16550 output
│   │   ├── codegen_mips.c    # MIPS32 (o32) + MIPS64 (n64), big-endian, delay slots
│   │   ├── codegen_ppc.c     # PowerPC32/64, big-endian, r3-r10 args, sc syscalls
│   │   ├── codegen_bytecode.c# portable .essb emitter for --emit-bytecode/--vm
│   │   └── emit_x86_64_bin.c # in-process x86-64 encoder + ELF64/PE32+ writer (-nn)
│   ├── platform/
│   │   ├── platform.c / .h   # target -> platform ops dispatch
│   │   ├── platform_linux.c  # x86-64 Linux _start, syscalls 0/1/2/3/9/11/41/43/49/50/54/57/59/60/61
│   │   ├── platform_freestanding.c # x86-64 bare metal, port 0xE9, .bss arena
│   │   ├── platform_x86_32.c # i386 int 0x80, exit 1, read 3, write 4, open 5, close 6
│   │   ├── platform_x86_16.c # BIOS int 10h teletype, int 21h exit, org 0x100/0x7C00
│   │   ├── platform_arm32.c  # VersatilePB PL011 UART0 0x101F1000, ELF @ 0x10000
│   │   ├── platform_riscv64.c# NS16550 UART 0x10000000, ELF @ 0x80000000
│   │   ├── platform_mips.c   # MIPS32/64 Linux syscalls (base 4000/5000)
│   │   ├── platform_ppc.c    # PPC32/64 Linux syscalls (r0 number, r3-r8 args)
│   │   ├── platform_win32.c  # PE32 kernel32 stdcall wrappers, entry _main
│   │   ├── platform_win64.c  # PE32+ kernel32 MS x64 wrappers, entry _start
│   │   ├── direct_run.c / .h # -dr: in-memory image + execution, temp fallback
│   │   ├── pe_linker.c / .h  # built-in COFF reader + PE32/PE32+ writer
│   │   └── toolchain.c / .h  # shell quoting, tool discovery, linker invocation/dispatch
│   └── vm/
│       ├── bytecode.c / .h   # .essb format ("ESSB"), opcodes, reader/writer
│       ├── vm.c / vm.h       # slot-machine interpreter
│       └── essvm.c           # standalone essvm executable
├── src_ess/essc.ess          # E//-written bootstrap compiler (stage1/stage2 pipeline)
├── lib/                      # bundled pure-E// modules: hash.ess, crypto.ess
├── examples/                 # feature, hardware, network, negative test programs
├── demos/                    # project_demo, c_hybrid_demo, sdl_demo
├── tools/                    # build.ess and ess_audit.ess (static safety auditor)
├── tests/                    # negative E// tests, helper C, TCP client
├── docs/                     # reStructuredText chapters 01-12 + README.md map
├── releases/                 # per-version RST release notes (v0.1.0 ... v0.5.0)
├── etc/installer_win.nsi     # NSIS Windows installer (dark theme, components, PATH)
└── assets/installer/         # installer BMP v3 and ICO artwork
```

Key data flow: `main.c` reads the source (expanding `use` paths), runs
`lexer -> parser -> ast -> analyzer` (slot assignment, ownership/lifetime and
hybrid-mode checks), then selects a code generator from `target.c`. Native
backends emit target assembly plus platform runtime helpers; `platform_*` and
`toolchain.c` assemble/link (NASM+GNU ld, GNU as+ld, or builtin PE linker), or
`-nn` routes x86-64 assembly to `emit_x86_64_bin.c`. Direct-run (`-dr`) captures
assembly in memory, asks `emit_x86_64_bin.c` for an ELF64/PE32+ buffer, and runs it
via `direct_run.c` (Linux memfd; Windows self-deleting temp executable), falling
back to a self-deleting assembler/linker temp build for unsupported constructs.
Bytecode mode uses `codegen_bytecode.c` and `vm/`. `essc build` interprets
`build.ess` via `build.c`.

Target quick reference (authoritative table in `src/target.c`):

| `--target` | Word | Endian | Backend / syntax | Platform / output |
| --- | --- | --- | --- | --- |
| `x86_64-linux` (default on POSIX) | 8 | little | `codegen_x86_64`, NASM | Linux syscalls, ELF64 |
| `x86_64-freestanding` | 8 | little | `codegen_x86_64`, NASM | Port 0xE9, static `.bss`, ELF64 |
| `x86_32` | 4 | little | `codegen_x86_32`, NASM | i386 Linux `int 0x80`, ELF32 |
| `x86_16` | 2 | little | `codegen_x86_16`, NASM `-f bin` | `.COM` (`--org=0x100`) or `--boot` 512-byte boot sector |
| `arm32` | 4 | little | `codegen_arm32`, GNU as | VersatilePB PL011 UART, ELF32 @ 0x10000 |
| `riscv64` | 8 | little | `codegen_riscv64`, GNU as | NS16550 UART, ELF64 @ 0x80000000 |
| `win32` (default on 32-bit Windows hosts) | 4 | little | `codegen_x86_32`, NASM `-f win32` | PE32, kernel32, entry `_main` |
| `win64` (default on 64-bit Windows hosts) | 8 | little | `codegen_x86_64` (MS ABI), NASM `-f win64` | PE32+, kernel32, entry `_start` |
| `mips32` | 4 | big | `codegen_mips`, GNU as | Linux MIPS o32, ELF32 |
| `mips64` | 8 | big | `codegen_mips`, GNU as | Linux MIPS n64, ELF64 |
| `ppc32` | 4 | big | `codegen_ppc`, GNU as | Linux PowerPC, ELF32 |
| `ppc64` | 8 | big | `codegen_ppc`, GNU as | Linux PowerPC64, ELF64 |
| bytecode + VM | 8 slots | target-independent | `codegen_bytecode.c` + `vm/` | `.essb` (`essc --emit-bytecode`, `--vm`, `essvm`) |

CLI surface (see `src/main.c`): `essc <input.ess> [-o output] [--target=...]
[--endian=little|big] [--emit-asm] [--emit-bytecode] [--vm] [--test]
[-nn|--no-nasm] [-dr|--direct-run [-- args...]] [--linker=builtin|zig|ld]
[-l<lib>] [-L<path>] [--org=<addr>] [--boot]` and the
`essc build [-f build.ess]` subcommand.
`--test` builds the unit-test runner: top-level `test "..." { ... }` blocks
with `assert(cond);` run in declaration order (`[PASS] <name>` per block,
`N passed` summary); a failed assert exits 1 with the test name and line on
stderr, and normal builds strip test blocks entirely (see
`make test-unit` and `examples/unit_test_demo.ess`).
`-dr`/`--direct-run` compiles and executes without leaving output files on disk;
arguments after the `.ess` input or after `--` become program `argv(1)...`, and a
first-line `#!...` shebang is skipped by the lexer.

---

## 4. Mandatory verification workflow

Every change must pass the core suite before being left for review:

```console
make clean && make && make test
```

`make test` builds `essc` and `essvm` and runs bootstrap, apps, comments, `use`,
unit tests, build system, tools, extern, SDL (skips if SDL2 is absent), `-nn`,
and direct-run checks.
If your change touches any backend, platform layer, calling convention,
syscall helper, linker, or endianness handling, also run:

```console
make test-cross            # all --target checks, boot sector, ARM/RISC-V UART, PE/Wine
make test-no-nasm         # -nn ELF64 + PE32+ + rejection on unsupported targets
```

Useful focused targets while developing: `make test-apps`, `make test-tools`,
`make test-build-sys`, `make test-endian`, `make test-advanced`,
`make test-targets`, `make test-x86-16`, `make test-arm32`,
`make test-riscv64`, `make test-mips-ppc-asm`, `make test-win32`,
`make test-win64`, `make test-structs-cross`, `make test-switch-cross`,
`make test-direct-run`, `make test-unit`, `make bootstrap`. Cross targets print skip messages when
optional toolchains or QEMU/Wine are missing; do not make them hard-fail on absent
optional tools.

Manual smoke for generated code:

```console
./essc examples/hello.ess --emit-asm -o build/hello && ./build/hello
./essc --emit-bytecode -o build/vm_test.essb examples/vm_test.ess && ./essvm build/vm_test.essb
./essc --test examples/unit_test_demo.ess -o build/ut_demo && ./build/ut_demo
./essc -nn examples/hello.ess -o build/hello_nn && ./build/hello_nn
./essc -dr examples/hello.ess && ./essc -dr examples/cli_wordcount.ess 'the quick brown fox'
./essc --target=win64 --emit-asm examples/hello.ess -o build/hello_win64
./essc --target=win32 examples/arena_test.ess -o build/arena_win32
```

Also check `git status --short` so build artifacts (`essc`, `essvm`, `build/`,
`*.asm`, `*.o`, `*.essb`) are not accidentally staged, and ensure `AGENTS.md`
and `.agents/` remain visible to git (not ignored).

---

## 5. Where to make common changes

- **Language syntax/type/semantic changes:** use
  `.agents/skills/add-language-feature/SKILL.md` — update frontend, AST,
  analyzer, bytecode/VM, all seven native codegens (12 targets), `-nn` encoder,
  Makefile tests, and `docs/`.
- **Target ABI, platform helpers, register tables, frames, syscalls,
  endianness, new architecture/target:** use
  `.agents/skills/abi-and-backends/SKILL.md`.
- **Windows PE/COFF linking, kernel32 imports, Win32/Win64 runtime helpers,
  NSIS installer, installer artwork:** use
  `.agents/skills/windows-pe-and-nsis/SKILL.md`.
- **Version bumps, release notes, README badges, Nix/Flake, AUR, CI packaging:**
  use `.agents/skills/release-and-packaging/SKILL.md`.
- **Bundled modules:** `lib/hash.ess` and `lib/crypto.ess` are plain portable
  E// — no inline assembly, no globals, no allocation — so every `--target`
  compiles them. They are checked against RFC/NIST vectors by
  `examples/crypto_hash_test.ess` and `make test-lib`; keep both green when
  touching them, and ship `lib/` with `Makefile`, `default.nix`,
  `etc/installer_win.nsi`, and the CI artifact lists. `use "lib/..."` falls
  back to the compiler's own directory or `<prefix>/share/e-lang` (see
  `parser_set_lib_dir` in `src/frontend/parser.c`).
- **Toolchain/build changes:** keep `Makefile` the source of truth, update
  `default.nix`/`flake.nix` wrap `PATH` when new host tools are needed, and keep
  shell quoting in `src/platform/toolchain.c` safe on POSIX and `_WIN32`.
- **Docs:** reStructuredText chapters in `docs/` use `.. code-block:: ess|text|nasm|console`
  and cross-references; `docs/README.md` is the Markdown map. Keep examples in
  sync with tested behavior. Do not convert Markdown/RST formats casually.
- **Demos/tools:** `demos/project_demo` and `demos/c_hybrid_demo` have
  `build.ess` files exercised by `make test-build-sys`;
  `tools/ess_audit.ess` is exercised by `make test-tools`.

When in doubt, read the implementation and `Makefile` first; the code, generated
assembly, and tests are the source of truth.
