<div align="center">

<img src="https://raw.githubusercontent.com/AndresDev859674/e-lang/refs/heads/master/assets/mascot.svg" width="300" alt="E//">

# E// (`.ess`)

**My answer to C++ and Rust is their lightness, despite also being a hybrid programming language, and their absolute speed. No dependencies, no libc, and no runtime :)**

<p align="center">
  <img src="https://shields.io/badge/release-0.5.0-C84638?style=flat&labelColor=111111"></a>
  <a href="LICENSE"><img alt="License: BSD 2-Clause" src="https://shields.io/badge/license-BSD%202--Clause-C84638?style=flat&labelColor=111111"></a>
</p>

</div>

> [!NOTE]
> This programming language is still VERY EARLY and not as advanced as C, so don't expect it to take us that long to reach version 1.0, And by the way, I'm doing this project purely out of passion. 

> [!WARNING]
> **E// is under active development.** Both the documentation and language syntax are subject to frequent changes. Avoid building production software with E// until a stable release is announced.

E// is a direct response to C++'s endless complexity, hidden costs, and manual memory leaks, and to Rust's heavyweight borrow checker and Cargo ecosystem. It keeps the good parts—modern ergonomics, memory safety, portability—without the bloat: a tiny C99 compiler finishes in milliseconds, Arenas and Memory Sessions free memory deterministically with no GC and no borrow inference, and `@low`/`@high` make the boundary between hardware control and everyday convenience explicit.

The programmer should be able to see, and control, exactly what the machine does—whether the program is a word-count CLI, a config parser, a sorting algorithm, a game, a kernel, or a boot sector. `@high` sessions give everyday code dynamic strings and vectors; `@low` keeps registers, raw opcodes, bit-exact structs, and hardware byte order available without an escape hatch. Source compiles to target-specific assembly (NASM or GNU as), the assembler and linker produce an ELF or flat binary, and the program talks to the kernel, firmware, or UART directly. There is no garbage collector, no hidden allocator, and no C runtime in the output.

```ess
fn main() -> u64 {
    let msg: ptr<u8> = "Hello World!\n";
    sys_write(1, msg, 13);
    ret 0;
}
```

```console
$ make
$ ./essc examples/hello.ess -o build/hello
$ ./build/hello
Hello World!
```

---

## Why E// exists — zero bloat as an answer to C++ and Rust

C++ buys power with endless complexity, implicit costs, and manual memory management that leaks by default. Rust removes whole classes of bugs with a borrow checker and a Cargo ecosystem, but the compiler, build graph, and cognitive tax become their own kind of weight. E// takes a different path: **absolute lightweight design and zero bloat**, without giving up modern ergonomics or low-level control.

- **Absolute lightweight speed.** A tiny strict-C99 compiler parses, analyzes, and emits assembly in milliseconds. The multi-target compiler is about 240 KB; the bytecode VM stays about 26 KB. Programs link no libc.
- **Zero-GC deterministic memory safety.** Memory comes from Arenas and Memory Sessions, is owned explicitly with `move`, and is released at scope exit—no borrow checker, no reference counting, no tracing collector, no hidden allocation.
- **Explicit hybrid control.** `@low` gives cycle-accurate hardware access; `@high` gives `str`, `vec<T>`, `if`/`while`, and sessions. Both live in one universal language with no invisible barriers.
- **General-purpose by default.** CLI tools, services, parsers, algorithms, games, and user-space apps are first-class programs here, not an afterthought to OS development.
- **No heavy build system.** One command compiles a program: `essc input.ess -o output`. No manifests, no dependency resolver, no build graph. Direct source inclusion with `use "path/file.ess";` attaches your own `.ess` libraries; paths resolve relative to the current file, then the working directory, then the compiler's own bundled `lib/` modules; circular includes are rejected and each file is included once. When a project outgrows one command, an optional `build.ess` script drives `essc build` with the same zero-dependency toolchain.
- **Hardware is first-class.** Raw bytes, inline NASM, explicit register binding, bit-exact structs, and native byte-order swaps remain language features.
- **Pragmatic diagnostics.** The compiler does not nag about unused variables, widening, or raw addresses. It only stops on real memory-safety violations such as use-after-move or escaping arena pointers.
- **Constrained hardware is a proof point, not the label.** The toolchain also fits a 16-bit IBM PC with 640KB RAM, which simply shows how little weight the design carries.

| Concern | C++ | Rust | E// |
| --- | --- | --- | --- |
| Build experience | Headers, templates, link complexity | Cargo workspace, resolver, long compile times | One command or a tiny `build.ess` script, milliseconds |
| Memory safety | Manual `new`/`delete`, leaks by default | Borrow checker + lifetime annotations | Arenas + Sessions + explicit `move`, no GC |
| Runtime cost | Hidden constructors/destructors | Hidden monomorphization and checks | No runtime, no libc, visible instructions |
| Hardware access | Available, but outside the type system | Available with unsafe escape hatches | `@low` is a first-class, explicit mode |
| Everyday apps | Yes, at full complexity cost | Yes, at ecosystem cost | Yes, with `str`, `vec<T>`, and sessions |

Read the full rationale in [`docs/01-PHILOSOPHY.rst`](docs/01-PHILOSOPHY.rst).

---

## Quick start

### Requirements

- A POSIX-like host with `gcc` (strict C99), `nasm`, and `ld`
- Windows hosts: MSYS2/MinGW (`_WIN32`, incl. `_WIN64`) and `nasm`; the built-in C99 PE linker needs no `ld`. Use `--linker=ld` (or `ESS_LINKER=ld`) for GNU `ld`, and `--linker=zig` for `zig cc`. 32-bit hosts default to `win32`, 64-bit hosts default to `win64`
- Optional cross-toolchains for other targets: `arm-none-eabi-as`/`ld`, `riscv64-elf-as`/`ld` (or `riscv64-linux-gnu-*`), `mips-linux-gnu-*`, `mips64-linux-gnuabi64-*`, `powerpc-linux-gnu-*`, `powerpc64-linux-gnu-*`; MinGW `i686-w64-mingw32-*` / `x86_64-w64-mingw32-*` only when Windows targets are linked with `--linker=ld`
- Optional `qemu-system-arm`, `qemu-system-riscv64`, `qemu-system-i386`, `qemu-mips`, `qemu-mips64`, `qemu-ppc`, `qemu-ppc64`, and Wine for cross-target runtime checks
- Python 3 only for the optional TCP integration test

### Build
builds ./essc and ./essvm
```console
$ make
```

or run the test suites:

```console
$ make test       # language, apps, comments, memory, ownership, hardware, VM, bootstrap
$ make test-apps      # general-purpose CLI, config parser, sort/search apps
$ make test-lib       # bundled lib/hash.ess + lib/crypto.ess known-answer vectors
$ make test-advanced  # advanced: ELF reader, endianness, benchmark, TCP echo
$ make test-cross     # all --target backends, boot sector, ARM/RISC-V UART
```

### `Hello World!` Compilation/Run Test

```console
$ ./essc examples/hello.ess -o build/hello
$ ./build/hello
Hello World!
```

### Installation
#### Arch linux (AUR)
In AUR, the `essc-git` package is available

Using yay :
```console
$ yay -S essc-git
```
Using paru :
```console
$ paru -S essc-git
```

#### Windows

Download the installer for your architecture from the release assets:

- `e-lang-windows-amd64-installer.exe` (64-bit)
- `e-lang-windows-386-installer.exe` (32-bit)

Run the installer. It installs per user into `%LOCALAPPDATA%\Programs\e-lang` with no UAC/admin prompt, adds that directory to your user `PATH`, and registers an uninstaller under **Settings → Apps**. Open a new CMD or PowerShell window so the updated environment is visible, then run:

```console
> essc --help
> essvm
```

The standard installer bundles `nasm.exe`; the portable `-minimal` packages do not.

#### Nix / NixOS

The repository is a Nix flake:

```console
$ nix run github:AndresDev859674/e-lang -- hello.ess
$ nix profile install github:AndresDev859674/e-lang
$ nix develop
```

- `nix run` builds `essc` and runs it with the given arguments.
- `nix profile install` puts `essc` and `essvm` on your profile `PATH`.
- `nix develop` opens a shell with `gnumake`, `nasm`, `binutils`, `zig`, and `python3`, ready for `make test` and `make test-cross`.

Without flakes, `nix-build default.nix` builds the same package. The installed `essc` is wrapped with `nasm` and `binutils` on `PATH`, so assembly and linking work on NixOS without manual environment setup.

### CLI

```text
usage: essc <input.ess> [-o output] [--target=<name>] [--endian=little|big] [--org=addr] [--boot] [--linker=builtin|zig|ld] [-l<lib>] [-L<path>] [--emit-asm | --emit-bytecode | --vm] [--test] [-nn | --no-nasm] [-dr | --direct-run [-- args...]]
       essc build [-f build.ess]
```

| Flag | Meaning |
| --- | --- |
| `-o <path>` | Output path; missing parent directories are created. Defaults to the input name without `.ess`. |
| `--target=<name>` | Backend/object format (see the target table below). Default `x86_64-linux`. |
| `--endian=little` | Default byte order for unannotated multi-byte values (native default). |
| `--endian=big` | Default byte order for unannotated multi-byte values. |
| `--org=<addr>` | x86-16 load address; default `0x100` (`.COM`) or `0x7C00` with `--boot`. |
| `--boot` | x86-16: pad to 512 bytes and append the `55 AA` boot signature. |
| `--linker=builtin\|zig\|ld` | Windows PE linker. `builtin` (default) is the in-process C99 COFF/PE linker; `ld` and `zig` are optional external linkers. Also settable with `ESS_LINKER`. |
| `-l<lib>` | Links a shared/import library. On ELF targets this adds the dynamic loader and `-l<lib>` for `ld`. |
| `-L<path>` | Adds a library search directory for the link step. |
| `-nn`, `--no-nasm` | **[experimental]** Emits x86-64 machine code directly and writes the executable itself: ELF64 on `x86_64-linux`, PE32+ on `win64`. No `nasm` or `ld` is invoked. |
| `-dr`, `--direct-run` | **[experimental]** Compiles and runs the program without leaving compiled files on disk. Linux `x86_64-linux` executes from an anonymous `memfd`; Windows hosts run a self-deleting temporary executable (`win64` uses the in-process PE32+ emitter, `win32` uses the assembler/linker fallback). Everything after the `.ess` input — including flags such as `--help` or `-o` — is forwarded to the program, and a `--` directly after the input is dropped as a separator; `essc` exits with the program's status. Mutually exclusive with `-o`, `--emit-asm`, `--emit-bytecode`, and `--vm` when those come before the input. |
| `--emit-asm` | Keep the generated `<output>.asm` next to the executable. |
| `--emit-bytecode` | Write an `.essb` bytecode file instead of a native binary. |
| `--vm` | Compile to bytecode and execute it immediately. |
| `--test` | Build the test runner: executes every `test "..." { ... }` block instead of `main()` and exits non-zero on a failed `assert`. Normal builds strip test blocks entirely. |

```console
$ ./essc examples/hello.ess --emit-asm -o build/hello   # keep build/hello.asm
$ ./essc --target=x86_32 examples/hello.ess -o build/hello32
$ ./essc --target=x86_16 --boot examples/boot_ibm_pc.ess -o build/boot.bin
$ ./essc --target=arm32 examples/bare_arm32.ess -o build/bare_arm32
$ ./essc --target=riscv64 examples/bare_riscv64.ess -o build/bare_riscv64
$ ./essc examples/vm_test.ess --emit-bytecode -o build/vm_test.essb
$ ./essvm build/vm_test.essb
$ ./essc -dr examples/hello.ess                             # compile + run in RAM
$ ./essc -dr examples/cli_wordcount.ess 'the quick brown fox'
```

### Experimental zero-toolchain mode (`-nn`)

``essc -nn program.ess -o program`` skips ``nasm`` and ``ld``: the compiler encodes x86-64 machine code in-process and writes the executable itself, as ELF64 on ``x86_64-linux`` or PE32+ on ``win64`` (including the kernel32 import table). It is experimental and limited to those two targets; other targets are rejected with a one-line error.

### Direct-run mode (`-dr` / `--direct-run`)

``essc -dr program.ess [args...]`` compiles a program and executes it without writing
compiled files to disk. On Linux ``x86_64-linux`` the compiler builds the ELF64 image
in memory and executes it from an anonymous ``memfd_create`` descriptor through
``/proc/self/fd``. On Windows hosts ``win64`` builds PE32+ in memory and runs it from
a temporary executable that is deleted immediately afterwards; ``win32`` uses the
normal assembler/linker path with self-deleting temporary files. If the in-process
x86-64 encoder cannot handle a construct, direct-run falls back to a self-deleting
assembler/linker temp build instead of failing.

Arguments after the input ``.ess`` file are forwarded to the program: ``argv(0)`` is
the input ``.ess`` path and the forwarded arguments start at ``argv(1)``. That
includes flags, so ``essc -dr prog.ess --help`` passes ``--help`` to the program
instead of printing ``essc``'s own help; a ``--`` directly after the input is
dropped as a separator (``essc -dr prog.ess -- --flag`` passes only ``--flag``).
``essc`` then exits with the program's exact status — including ``128 + signal``
when the program is killed. ``-dr`` cannot be combined with ``-o``, ``--emit-asm``,
``--emit-bytecode``, or ``--vm``, and targets other than the host executable format
(``x86_64-linux`` on Linux, ``win64``/``win32`` on Windows) are rejected with a
one-line error. A shebang line (``#!...``) at the very start of line 1 is ignored, so
scripts can start with ``#!/usr/bin/env -S essc -dr``.

The Linux ``memfd`` path needs no temporary directory at all: the assembly is
buffered in memory and the image is executed straight from the descriptor, so
``TMPDIR`` may even be missing. Artifacts that do need the disk — the
assembler/linker fallback build — live in ``$TMPDIR`` and are removed on normal
completion and from a ``SIGINT``/``SIGTERM``/``SIGHUP``/``SIGQUIT`` handler, so an
interrupted run does not leave directories behind. If the kernel refuses to execute
the in-memory image, direct-run falls back to that on-disk build rather than
reporting a bare exit status of 127.

### Unit testing (`--test`)

Unit testing is part of the language, with no framework or external runner.
A top-level `test "description" { ... }` block holds ordinary statements
plus `assert(cond);`:

```ess
use "lib/hash.ess";

test "crc32 known vector" {
    let data: ptr<u8> = "123456789";
    assert((crc32(data, 9) & 0xFFFFFFFF) == 0xCBF43926);
}
```

`essc --test file.ess -o run_tests` compiles the file with a synthesized
test-runner `main()` that runs every test block in declaration order (an
existing user `main()` is replaced), prints `[PASS] <description>` after
each passing block and an `N passed` summary, then exits `0`. A failed
`assert` writes `essc: assert failed: test "<description>", line <N>` to
stderr and exits `1` immediately. `--test` combines with `-dr`
(`essc --test -dr file.ess`) and with every native `--target`.

Normal builds (`essc file.ess -o out`) strip all test blocks before
analysis, so production binaries and bare-metal images carry zero test
overhead; a file with only test blocks and no `main()` therefore compiles
under `--test` alone. `assert(cond);` also works in ordinary functions,
where the diagnostic names only the source line.

`examples/unit_test_demo.ess` exercises `lib/hash.ess` plus struct/enum
logic from four test blocks. `make test-unit` — part of `make test` —
checks the passing runner, the failing-assert exit code, and that normal
builds ignore test blocks.

### Bundled modules (`lib/`)

Two pure-E// modules ship with the compiler: plain portable language only — no
inline assembly, no globals, no allocation, no runtime — so they compile for
every `--target`.

| Module | Contents |
| --- | --- |
| `lib/hash.ess` | `crc32(data, len) -> u32` (IEEE 802.3, poly `0xEDB88320`), `fnv1a_64(data, len) -> u64`, `djb2_64(data, len) -> u64` |
| `lib/crypto.ess` | `struct Sha256Ctx` with `sha256_init` / `sha256_update` / `sha256_final`, one-shot `sha256(data, len, out)`, `hex_encode(src, len, dst)`, `chacha20_xor(key, nonce, counter, input, output, len)` (RFC 8439), and `ct_memeq(a, b, len)` constant-time compare |

```ess
use "lib/hash.ess";
use "lib/crypto.ess";

fn main() -> u64 {
    let data: ptr<u8> = "123456789";
    let digest: u8[32];
    let text: ptr<u8> = "abc";

    let crc: u64 = crc32(data, 9) & 0xFFFFFFFF;   // 0xCBF43926
    sha256(text, 3, digest);                       // ba7816bf...0015ad
    ret crc;
}
```

`use` paths are resolved against the directory of the including file first,
then the working directory, then the compiler's own search root: the
directory that holds `essc` (portable layout, `lib/` beside the binary) or
`<prefix>/share/e-lang` (prefix installs such as Nix). `use "lib/hash.ess";`
therefore works from any working directory, and the installer, the Nix
package, and every release archive ship `lib/` in that layout.

`examples/crypto_hash_test.ess` checks both modules against RFC/NIST
known-answer values (CRC-32 check value, FNV-1a and DJB2 vectors, FIPS 180-4
SHA-256 examples, the RFC 8439 ChaCha20 block vector) and is run by
`make test-lib`, by `make test`, and through `-dr`.

### `essc build` and `build.ess`

For multi-file projects, `essc build` looks for `build.ess` in the current directory (or takes `-f <file.ess>`) and interprets it as ordinary E// code. The script calls a small set of build builtins to declare what to produce:

| Builtin | Meaning |
| --- | --- |
| `build_exe(name, src_path)` | Registers an E// executable target. |
| `build_target(target_triple)` | Sets `--target`, for example `"x86_64-linux"` or `"arm32"`. |
| `build_out_dir(dir)` | Sets the output directory (default `"build"`). |
| `build_opt(flag)` | Passes an extra compiler flag, for example `"--emit-asm"`. |
| `build_run(cmd)` | Runs a post-build command or test binary. |
| `build_cc(compiler)` | Sets the C compiler (default `"cc"`, or `"gcc"` on MinGW/Windows). |
| `build_c_flags(flags)` | Appends flags for C compilation, for example `"-std=c99 -O2 -Wall -Iinclude"`. |
| `build_c_obj(obj_name, c_src_path)` | Compiles a C source into `<out_dir>/<obj_name>.o` (`.obj` on Windows targets). |
| `build_c_exe(exe_name, c_src_path)` | Compiles and links a C executable, including objects registered with `build_link_obj`. |
| `build_link_obj(obj_path)` | Offers an object file to subsequent `build_c_exe` targets. |
| `build_static_lib(lib_name, obj_path)` | Archives an object into `<out_dir>/lib<lib_name>.a` with `ar rcs`. |
| `build_link_lib(name)` | Adds `-l<name>` to subsequent E// and C executable link steps. |
| `build_cmd(command)` | Runs an arbitrary pre-build/tool command in the project directory; aborts on failure. |

Every target is timestamp-checked before it runs: if the output already exists and is newer than its source (and registered objects), the step is skipped and `up-to-date <name>` is printed. `build_run` commands still execute. `build_cmd` runs immediately while the script is being interpreted, before the manifest executes.

A polyglot script can mix E// and C:

```ess
fn main() -> u64 {
    build_out_dir("build");
    build_c_flags("-std=c99 -O2 -Wall -Wextra");
    build_c_obj("helper", "helper.c");
    build_static_lib("helper", "build/helper.o");
    build_link_obj("build/helper.o");
    build_c_exe("c_app", "c_app.c");
    build_exe("main_ess", "main.ess");
    build_run("./build/c_app");
    build_run("./build/main_ess");
    ret 0;
}
```

The complete example lives in [`demos/c_hybrid_demo/`](demos/c_hybrid_demo).

```ess
// build.ess
fn main() -> u64 {
    build_out_dir("build");
    build_exe("project_demo", "main.ess");
    build_opt("--emit-asm");
    build_run("./build/project_demo");
    ret 0;
}
```

```console
$ ./essc build
  build project_demo
  run ./build/project_demo
6 120
```

The script runs with the directory containing `build.ess` as its working directory, so source paths, the output directory, and `build_run` commands are all project-relative. See [`demos/project_demo/`](demos/project_demo) for a complete multi-file project (`build.ess`, `main.ess`, `math_utils.ess`).

### Calling C libraries with `extern fn`

A bodyless `extern fn` declares a C-ABI symbol; calls use the target's native calling convention and the assembler emits an external reference:

```ess
extern fn SDL_Init(flags: u32) -> u32;
extern fn SDL_Delay(ms: u32) -> u64;

fn main() -> u64 {
    SDL_Init(0x20);
    SDL_Delay(16);
    ret 0;
}
```

Link the library with `-l<lib>` (and `-L<path>` for a search directory):

```console
$ ./essc main.ess -lSDL2 -o build/app
$ ./essc main.ess -Lbuild -lhelper_fn -o build/app
```

On ELF targets the link step adds the platform dynamic loader and the requested libraries, so the executable resolves shared objects without linking `libc` into the E// program itself. On Windows, `-l`/`-L` are passed to the optional `ld` or `zig` linker (`--linker=ld|zig`); the built-in PE linker handles the kernel32 imports. The full SDL2 window demo is in [`demos/sdl_demo/`](demos/sdl_demo).

### Static auditing with `tools/ess_audit.ess`

[`tools/ess_audit.ess`](tools/ess_audit.ess) is a zero-dependency source scanner written in E// using user-defined functions, typed parameters, and the unary `-`, `!`, and `~` operators. It walks a `.ess` file, skips comments and string literals, and reports:

- `raw { ... }` machine-code blocks,
- `asm { ... }` inline assembly,
- `sys_run(...)` external command execution,
- `arena`/`session` reservations larger than 65536 bytes.

```console
$ ./essc tools/ess_audit.ess -o build/ess_audit
$ ./build/ess_audit examples/hello.ess
ess_audit: clean
$ ./build/ess_audit examples/hw_test.ess
ess_audit: raw machine code at line 24
ess_audit: inline assembly at line 28
ess_audit: 2 finding(s)
$ echo $?
1
```

It exits `0` when clean, `1` when findings exist, and `2` on usage or file errors. `make test-tools` checks both the clean and risky cases. An optional [`tools/build.ess`](tools/build.ess) builds it through the native runner with `essc build -f tools/build.ess`.

### Targets

| `--target` | Output | Syscalls / firmware | Notes |
| --- | --- | --- | --- |
| `x86_64-linux` (default) | ELF64 | Linux `syscall` | Full language, including `str`/`vec<T>`, sockets, and `sys_run`. |
| `x86_64-freestanding` | ELF64 | Port 0xE9 debug output; `cli; hlt` exit | Static `.bss` arena; full language. |
| `x86_32` | ELF32 | `int 0x80` | 32-bit registers; static arena; no session-backed `str`/`vec<T>`. |
| `x86_16` | Flat binary | BIOS `int 10h` teletype; `int 20h`/halt exit | 16-bit values, `.COM` or boot sector. |
| `arm32` | ELF32 @ `0x10000` | PL011 UART0 MMIO | GNU as; `rev` swaps; `arm-none-eabi-*`. |
| `riscv64` | ELF64 @ `0x80000000` | NS16550 UART MMIO | GNU as; shift/mask swaps; `riscv64-elf-*`. |
| `win32` | PE32 `.exe` | Windows `kernel32.dll` (`GetStdHandle`, `WriteFile`, `VirtualAlloc`, `VirtualFree`, `ExitProcess`, ...); stdcall | NASM `-f win32` + built-in C99 PE linker (`ld -m i386pe` or `zig cc` with `--linker=ld\|zig`); `_main`; `_Name@N`. On Windows, `_WIN32` + 32-bit hosts default here. |
| `win64` | PE32+ `.exe` | Windows `kernel32.dll`; Microsoft x64 ABI (RCX/RDX/R8/R9, 32-byte shadow, 16-byte alignment) | NASM `-f win64` + built-in C99 PE linker (`ld -m i386pep` or `zig cc` with `--linker=ld\|zig`). On Windows, `_WIN32` + `_WIN64` hosts default here. |
| `mips32` | ELF32 big-endian Linux | Linux MIPS32 syscalls (`syscall`, `$v0`, `$a0`-`$a3`); `nop` delay slots | GNU MIPS as/ld; `mips32`; `reg` names `v0`, `a0`, `t0`, `s0`, `ra`, ...; `le_*`/`be_*` swaps. |
| `mips64` | ELF64 big-endian Linux | Linux MIPS64 syscalls (`syscall`, `$v0`, `$a0`-`$a3`); `nop` delay slots | GNU MIPS as/ld; `mips64`; target-aware 32/64-bit ops. |
| `ppc32` | ELF32 big-endian Linux | Linux PowerPC syscalls (`sc`, `r0`, `r3`-`r10`, `lr`); big-endian default | GNU PowerPC as/ld; `ppc32`; `reg` names `r0`, `r1`, `r3`, `r4`, ...; `le_*` byte swaps. |
| `ppc64` | ELF64 big-endian Linux | Linux PowerPC syscalls (`sc`, `r0`, `r3`-`r10`, `lr`); big-endian default | GNU PowerPC as/ld; `ppc64`; `ld`/`std`, `mflr`/`mtlr`. |

```console
$ ./essc --target=win32 examples/hello.ess -o build/hello32.exe
$ ./essc --target=win64 examples/hello.ess -o build/hello64.exe
$ ./essc --target=mips32 examples/bare_mips32.ess -o build/bare_mips32
$ ./essc --target=mips64 examples/hello.ess -o build/hello_mips64
$ ./essc --target=ppc32 examples/bare_ppc32.ess -o build/bare_ppc32
$ ./essc --target=ppc64 examples/hello.ess -o build/hello_ppc64
```

`--emit-asm` works for every target even when its cross-assembler is absent. Bytecode (`--emit-bytecode`, `--vm`) ignores `--target`. See [`docs/12-PORTING-GUIDE.rst`](docs/12-PORTING-GUIDE.rst) for ABI and toolchain details.

### Windows release variants

Windows artifacts are published in three shapes:

| Variant | Contents | Linking |
| --- | --- | --- |
| `windows-amd64`, `windows-386` (standard) | `essc.exe`, `essvm.exe`, `nasm.exe`, `LICENSE.nasm`, `LICENSE`, `README.md`, `lib/` | built-in C99 PE linker; no `ld.exe` or `zig.exe` |
| `windows-amd64-zig`, `windows-386-zig` | standard contents plus `zig.exe`, `LICENSE.zig`, and a minimal `zig/lib/std/` marker directory (not the full Zig library tree) | built-in linker by default; `--linker=zig` available |
| `windows-amd64-minimal`, `windows-386-minimal` | `essc.exe`, `essvm.exe`, `LICENSE`, `README.md`, `lib/` | built-in linker; expects `nasm` on `PATH` |

The built-in linker reads NASM's COFF object, resolves `.text`/`.data`/`.rdata`/`.bss`, applies x86 and x86-64 COFF relocations, and writes a PE32 or PE32+ image with a kernel32 import table and IAT. The standard package therefore needs only `nasm` to assemble sources.

Installer builds (`e-lang-windows-amd64-installer.exe`, `e-lang-windows-386-installer.exe`) are generated from `etc/installer_win.nsi` and install the standard bundle per user with `PATH` integration.

---

## Verified feature matrix

Everything below is exercised by `make test`, `make test-apps`, and `make test-advanced` in this repository.

| Area | What works today |
| --- | --- |
| **Arenas** | `arena N { ... }`; bump allocation with `alloc(n)`; automatic `munmap` at scope exit; nested arenas; per-connection arenas in loops. |
| **Ownership** | `move x` transfers a value; any later use or second move is a compile-time error. `send_buffer(x)` is the ownership sink. |
| **Scopes** | Nested `{ ... }` blocks, lexical shadowing, deterministic stack release and arena teardown. |
| **Types** | `u1`…`u64`, `bin<N>`, `ptr<T>`, `be_u16/32/64`, `le_u16/32/64`. |
| **Structs & arrays** | `struct Vec2 { x: u64, y: u64, }` with natural alignment and `sizeof(...)`; local structs, arena-allocated `ptr<Struct>`, `T[N]` arrays, element-scaled `arr[i]` / `ptr[i]`, `pts[i].field`, and aggregate literals (`Vec2 { x: 1 }`, `[1, 2]`) with zero padding. |
| **Bit-exact layouts** | `bitstruct` with arbitrary field widths and `pad: N;` zero padding, packed with `bitpack(...)`. |
| **Hardware** | `raw { 0b…, 0x… }` emits exact bytes; `opbin` emits known opcodes; `asm { "..." }` emits verbatim NASM. |
| **Registers** | `reg rax name: u64 = value;` binds a variable to a physical register; the accepted names follow the selected `--target` (`r0`/`s2` on ARM/RISC-V, `ax`/`si` on x86-16). |
| **General-purpose apps** | `str`, `vec<T>`, sessions, `if`/`while`, and zero-copy byte pointers in real CLI/parser/algorithm examples (`make test-apps`). |
| **Comments** | `//` line comments and C-style `/* ... */` block comments with accurate line tracking and an EOF diagnostic. |
| **Inclusion** | `use "path/file.ess";` top-level source inclusion; relative + working-directory resolution, the compiler's own `lib/` modules as a final tier, duplicate suppression, circular-include rejection. |
| **Bundled modules** | `lib/hash.ess` (`crc32`, `fnv1a_64`, `djb2_64`) and `lib/crypto.ess` (SHA-256, ChaCha20, `ct_memeq`, `hex_encode`) in portable E// with no runtime and no allocation; RFC/NIST vectors in `make test-lib`. |
| **Targets** | Native backends selected by `--target`: x86-64 Linux/freestanding, x86-32, x86-16, ARM32, RISC-V64, Windows `win32`/`win64`, MIPS32/64, PowerPC32/64; `make test-cross`. |
| **Endianness** | Explicit `be_*`/`le_*` types, `@endian(big|little)` bitstructs, `--endian=big`, little-endian targets, and big-endian MIPS/PowerPC targets with automatic `le_*`/`be_*` conversion. |
| **Functions** | `fn name(a: u64, b: u64) -> u64 { ... }` declarations, typed parameters, nested calls, recursion, and `-`/`!`/`~` unary operators. |
| **Extern C ABI** | `extern fn SDL_Init(flags: u32) -> u32;` bodyless declarations, `extern` assembly symbols, and `-l<lib>`/`-L<path>` dynamic linking against native shared libraries. |
| **Direct emitter** | `-nn` / `--no-nasm` encodes x86-64 machine code in-process and writes ELF64 or PE32+ directly, with no external assembler or linker. |
| **Direct-run** | `-dr` / `--direct-run` compiles and executes without leaving files on disk (Linux memfd, Windows self-deleting temp executable), forwards `argv(1)...`, skips a first-line shebang, and falls back to a self-deleting assembler/linker build when needed. |
| **Unit testing** | Top-level `test "..." { ... }` blocks with `assert(cond);`; `essc --test` runs them through a synthesized runner (`[PASS] <name>` per block, `N passed` summary, exit `0`), a failed assert prints the test name and line to stderr and exits `1`, and normal builds strip every test block (`make test-unit`). |
| **Constants & enums** | `const MAX: u64 = 64;` at top level or locally, `enum State { IDLE = 0, RUNNING, ERROR }`, and qualified access such as `State.RUNNING`. |
| **Switch** | `switch (v) { case State.IDLE => { ... } case 1 => { ... } default => { ... } }`, with duplicate case labels rejected. |
| **Control flow** | `if`/`else`, `while`, comparisons, arithmetic (`+ - * / %`), shifts and bitwise operators (`<< >> & | ^`). |
| **Syscalls** | `sys_write`, `sys_open`, `sys_read`, `sys_close`, `sys_run`, `argc`, `argv`, `rdtsc`, and TCP: `sys_socket`, `sys_bind`, `sys_listen`, `sys_accept`, `sys_setsockopt`. |
| **E//VM** | Portable stack-machine bytecode (`.essb`) executed by `essvm`; arenas, indexed memory, strings, `sys_write`, `+`/`-`, and bit packing. |
| **Self-hosting bootstrap** | `make bootstrap`: the C compiler builds an E//-written stage 1, which emits an independent stage 2 compiler that compiles `hello.ess`. Stage 2 is a string-literal subset compiler, not a full self-host; see [`docs/10-SELF-HOSTING.rst`](docs/10-SELF-HOSTING.rst). |

### Verified examples

| Example | Demonstrates | Verified output |
| --- | --- | --- |
| `examples/hello.ess` | strings, syscalls | `Hello World!` |
| `examples/arena_test.ess` | scopes, nested arenas | `arena` / `OK` / `arena` / `Hi` / `arena ok` |
| `examples/ownership_test.ess` | accepted move | `OK` / `ok` |
| `examples/hw_test.ess` | registers, bitstructs, `opbin`, `raw`, `asm` | raw bytes `0A 03` then `ok` |
| `examples/reg_scope_test.ess` | register bindings do not leak stack slots | `12` |
| `examples/vm_test.ess` | native and bytecode execution | `VM OK` / `*VM OK` |
| `examples/elf_reader.ess` | ELF64 header parsing | `ELF magic: 7f 45 4c 46`, `entry: 0x…` |
| `examples/endian_test.ess` | every endian mode | `endian test passed` |
| `examples/endian_vm_test.ess` | byte order in the VM | bytes `11 22 33 44 44 33 22 11` |
| `examples/fib_bench.ess` | register-bound hot loop, `rdtsc` | `fib(60) = 1548008755920` |
| `examples/net_echo.ess` | TCP echo, per-connection arena | echoes `E// echo` |
| `examples/fail_move.ess` | rejected use-after-move | one-line diagnostic |
| `examples/fail_scope.ess` | rejected arena escape | one-line diagnostic |
| `examples/unit_test_demo.ess` | `test` blocks + `assert`, run by `essc --test` (no `main()`) | `[PASS]` × 4 then `4 passed` |
| `examples/cli_wordcount.ess` | CLI text stats with `str`, `vec<T>`, session | `wordcount v1`, `lines=1`, `words=4`, `chars=19`, `longest=5` |
| `examples/kv_config_parser.ess` | `@high` formatting + `@low` zero-copy slices | `kv-config: zero-copy` and three `key=value` lines |
| `examples/algo_sort_search.ess` | insertion sort + binary search with a vector | `sorted:3 7 8 11 19 25 42`, `found 19 at 4` |
| `examples/boot_ibm_pc.ess` | x86-16 boot sector, BIOS text | 512 bytes, `55 AA` signature |
| `examples/bare_arm32.ess` | ARM32 UART + static arena + `rev16` | `ARM32 bare metal` under QEMU |
| `examples/bare_riscv64.ess` | RISC-V UART + arena + byte-reverse loop | `RISC-V bare metal` under QEMU |
| `examples/bare_mips32.ess` | MIPS32 `asm`, register binding, `le_u16` on big-endian | bytes `34 12` on MIPS32 |
| `examples/bare_ppc32.ess` | PowerPC `asm`, register binding, `le_u16` on big-endian | bytes `34 12` on PPC32 |
| `examples/use_test.ess` | `use "..."` source inclusion + shared `bitstruct` | `use ok` |
| `examples/use_lib.ess` | included `.ess` library | attached by `use_test.ess` |
| `examples/crypto_hash_test.ess` | RFC/NIST vectors for `lib/hash.ess` + `lib/crypto.ess` | `crypto_hash_test: all ok` |
| `examples/fn_calls_test.ess` | parameters, nested calls, recursion, unary `- ! ~` | `30 55 3628800 7 18446744073709551615 1 0` |
| `examples/extern_fn_test.ess` | `extern fn` + `-lhelper_fn` shared library | `extern ok` |
| `examples/structs_arrays_test.ess` | structs, `sizeof`, `ptr<Struct>`, fixed arrays, scaled indexing | `30 42 49 99 7 16 8 32 173` then `E//` |
| `examples/aggregate_init_test.ess` | struct/array literals, partial and nested initializers | `171 20 3 9` |
| `examples/enum_const_switch_test.ess` | `const` array sizes, `enum` values, `switch` | `20 20 90 99 3 1` |
| `demos/project_demo/` | `build.ess` + `main.ess` + `math_utils.ess` | `6 120` via `essc build` |

Concrete outputs:

```console
$ ./build/endian_test
be_u16 ok: 12 34
le_u16 ok: 34 12
be_u32 ok: 11 22 33 44
le_u32 ok: 44 33 22 11
be_u64 ok: 11 22 33 44 55 66 77 88
le_u64 ok: 88 77 66 55 44 33 22 11
big bitstruct ok: 7f 45 4c 46
little bitstruct ok: 7f 45 4c 46
scalar endian types ok
native u16: little (34 12)
endian test passed

$ ./build/fib_bench
fib(60) = 1548008755920
cycles: 892

$ ./build/elf_reader build/hello
ELF magic: 7f 45 4c 46
class: ELF64
entry: 0x0000000000401000

$ ./build/cli_wordcount 'the quick brown fox'
wordcount v1
lines=1
words=4
chars=19
longest=5

$ ./build/algo_sort_search
algo sort+search
sorted:3 7 8 11 19 25 42
found 19 at 4
```

### Everyday software, bare-metal soul

The same language that produces a 512-byte boot sector also builds practical user-space programs—quickly, because there is no heavy toolchain in the way. `cli_wordcount.ess` keeps word lengths in a `vec<u64>` and composes output with `str`; `kv_config_parser.ess` scans raw bytes with `@low` pointers and prints zero-copy slices while `@high` code handles formatting; `algo_sort_search.ess` implements insertion sort and binary search over a session-backed vector. All three share one model: a Memory Session owns the allocations and frees them at scope exit, with no GC, no borrow checker, and no hidden runtime. Hardware features are opt-in, never a barrier to writing ordinary software.

---

## Language at a glance

```ess
use "my_lib.ess";            /* attach your own .ess library */
use "lib/hash.ess";          /* or a bundled module: crc32/fnv1a_64/djb2_64 */

/* A bit-exact network header, big-endian on the wire.
   Block comments and // line comments both work here. */
@endian(big)
bitstruct NetHeader {
    src_port: u16;
    dst_port: u16;
    length: u32;
}

fn main() -> u64 {
    // Bind a real register.
    reg rbx counter: u64 = 0;
    counter = counter + 1;

    arena 4096 {
        let buf: ptr<u8> = alloc(1024);
        buf[0] = 0xFF;

        // Typed pointer with an explicit byte order.
        let port: ptr<be_u16> = buf + 2;
        port[0] = 8080;
    } // ess_arena_destroy injected here

    ret 0;
}

// Zero-dependency unit tests: stripped from normal builds,
// run by `essc --test` (which replaces main with a runner).
test "counter math" {
    assert(1 + 1 == 2);
}
```

What the compiler emits for that register add:

```nasm
mov rbx, 0
mov rax, rbx
push rax
mov rax, 1
mov r11, rax
pop rax
add rax, r11
mov rbx, rax
```

The full language surface — including the current gaps — is documented in [`docs/03-SYNTAX-AND-TYPES.rst`](docs/03-SYNTAX-AND-TYPES.rst).

---

## Toolchain performance

Measured on the development machine with the current tree (`make all` first, then repeated runs):

| Measurement | Result |
| --- | --- |
| `essc examples/hello.ess -o …` (full compile + NASM + LD) | **~12.6–13.3 ms** |
| Same command, frontend only (`--emit-bytecode`) | **~1.0–1.5 ms** |
| `essc examples/endian_test.ess` (full) | **~28–33 ms** |
| `essc` binary (all backends linked) | **~240,000 bytes** |
| `essvm` binary | **25,800 bytes** |
| Self-hosted stage 2 binary | **11,920 bytes** |
| `hello` native binary | **9,744 bytes** |
| `hello` bytecode | **342 bytes** |

The commonly quoted “~14 ms” and “12 KB self-hosted compiler” are therefore accurate for the current machine and tree, but they are measurements, not guarantees. Full compilation includes writing assembly, invoking `nasm`, and linking with `ld`.

---

## Repository layout

```text
.
├── src/                     # E//C bootstrap: strict C99 reference compiler
│   ├── main.c               # CLI and pipeline
│   ├── build.c              # `essc build`: build.ess interpreter and manifest runner
│   ├── common.c             # shared allocation, containers, diagnostics
│   ├── target.c             # --target table and register validation data
│   ├── frontend/            # source text to analyzed AST
│   │   ├── lexer.c          # tokens, literals, comments
│   │   ├── parser.c         # grammar, types, statements, @endian
│   │   ├── ast.c            # AST construction and teardown
│   │   └── analyzer.c       # symbols, scopes, arenas, moves, arity
│   ├── codegen/             # analyzed AST to assembly or bytecode
│   │   ├── codegen_x86_64.c # x86-64 NASM backend (Linux + freestanding)
│   │   ├── codegen_x86_32.c # x86-32 NASM backend
│   │   ├── codegen_x86_16.c # 16-bit real-mode flat-binary backend
│   │   ├── codegen_arm32.c  # ARMv7 GNU-as backend
│   │   ├── codegen_riscv64.c # RISC-V 64 GNU-as backend
│   │   ├── codegen_mips.c   # MIPS32 + MIPS64 GNU-as backend
│   │   ├── codegen_ppc.c    # PowerPC32 + PowerPC64 GNU-as backend
│   │   └── codegen_bytecode.c # portable bytecode backend
│   ├── platform/            # OS, firmware, and assembler/linker layers
│   │   ├── platform.c       # runtime platform-layer dispatcher
│   │   ├── platform_linux.c # Linux x86-64 ABI and syscall helpers
│   │   ├── platform_freestanding.c # x86-64 halt loop + static arena
│   │   ├── platform_x86_32.c # int 0x80 syscall layer
│   │   ├── platform_x86_16.c # BIOS teletype + flat binary layout
│   │   ├── platform_arm32.c # PL011 UART + linker setup
│   │   ├── platform_riscv64.c # NS16550 UART + linker setup
│   │   ├── platform_win32.c # Windows PE32 kernel32 (stdcall)
│   │   ├── platform_win64.c # Windows PE64 kernel32 (Microsoft x64)
│   │   ├── pe_linker.c      # built-in C99 COFF reader + PE32/PE32+ writer
│   │   ├── platform_mips.c # Linux MIPS32 + MIPS64
│   │   ├── platform_ppc.c  # Linux PowerPC32 + PowerPC64
│   │   └── toolchain.c     # assembler/linker discovery and invocation
│   └── vm/                  # portable bytecode execution
│       ├── bytecode.c       # .essb reader/writer
│       ├── vm.c             # E//VM interpreter
│       └── essvm.c          # standalone VM entry point
├── src_ess/essc.ess         # self-hosted bootstrap compiler written in E//
├── lib/                     # bundled pure-E// modules: hash.ess, crypto.ess
├── examples/                # apps, hardware, network, and negative examples
├── demos/                   # multi-file demo projects (project_demo)
├── tools/                   # E//-written developer tools (static safety auditor)
├── tests/                   # negative tests and the TCP test client
├── docs/                    # the knowledge base
├── etc/                     # installer and packaging configuration
├── releases/                # per-version release notes (reStructuredText)
├── default.nix              # Nix package (essc, essvm)
├── flake.nix                # Nix flake: packages, apps, devShell
├── Makefile
├── LICENSE                  # BSD 2-Clause License
├── SECURITY.md              # threat model and private vulnerability reporting
├── CONTRIBUTING.md          # development, testing, and patch guidelines
├── CODE_OF_CONDUCT.md       # community conduct and reporting
└── README.md
```

---

## Documentation index

Start with the philosophy, then follow the language and internals chapters in order.

| Document | Contents |
| --- | --- |
| [`docs/README.rst`](docs/README.rst) | Documentation map and reading paths. |
| [`docs/01-PHILOSOPHY.rst`](docs/01-PHILOSOPHY.rst) | Absolute lightweight design as an answer to C++/Rust, zero-GC determinism, explicit hybrid control. |
| [`docs/02-GETTING-STARTED.rst`](docs/02-GETTING-STARTED.rst) | Install, build, first program, CLI, tests, troubleshooting. |
| [`docs/03-SYNTAX-AND-TYPES.rst`](docs/03-SYNTAX-AND-TYPES.rst) | Grammar, comments, operators, types, statements, builtins, and gaps. |
| [`docs/04-MEMORY-AND-ARENAS.rst`](docs/04-MEMORY-AND-ARENAS.rst) | Arena allocation, scope teardown, overflow, and generated assembly. |
| [`docs/05-OWNERSHIP-SYSTEM.rst`](docs/05-OWNERSHIP-SYSTEM.rst) | `move`, use-after-move diagnostics, lifetime rules, and limits. |
| [`docs/06-HARDWARE-AND-BINARY.rst`](docs/06-HARDWARE-AND-BINARY.rst) | `raw`, `opbin`, `asm`, register binding, bitstructs, exact bytes. |
| [`docs/07-ENDIANNESS.rst`](docs/07-ENDIANNESS.rst) | `be_*`/`le_*`, `@endian`, `--endian`, `bswap`, VM behavior. |
| [`docs/08-SYSCALLS-AND-ABI.rst`](docs/08-SYSCALLS-AND-ABI.rst) | Process entry, syscall table, helper ABI, `sys_run`, TCP. |
| [`docs/09-COMPILER-INTERNALS.rst`](docs/09-COMPILER-INTERNALS.rst) | Pipeline, AST, slots, stack layout, codegen, diagnostics. |
| [`docs/10-SELF-HOSTING.rst`](docs/10-SELF-HOSTING.rst) | The bootstrap chain, what stage 2 really is, and its limits. |
| [`docs/11-EVM-BYTECODE.rst`](docs/11-EVM-BYTECODE.rst) | `.essb` format, opcode table, VM semantics, supported subset. |
| [`docs/12-PORTING-GUIDE.rst`](docs/12-PORTING-GUIDE.rst) | Adding an architecture, OS, or object format. |

---

## Releases

Release notes live in [`releases/`](releases/), one reStructuredText file per version:

- [`releases/v0.5.0.rst`](releases/v0.5.0.rst) — current
- [`releases/v0.4.1.rst`](releases/v0.4.1.rst)
- [`releases/v0.4.0.rst`](releases/v0.4.0.rst)
- [`releases/v0.3.0.rst`](releases/v0.3.0.rst)
- [`releases/v0.2.0.rst`](releases/v0.2.0.rst)
- [`releases/v0.1.0.rst`](releases/v0.1.0.rst)

---

## What E// does not have (yet)

Honesty is part of the design. The current implementation is intentionally small:

- No casts, character literals, floating point, or string interpolation.
- Comparisons are signed (`setl`/`setg`), while division is unsigned (`div`).
- Scalar `be_*`/`le_*` slot swaps are native-only; the VM applies byte order for typed pointer loads/stores.
- The bytecode backend supports straight-line code only: no `if`/`while`, no `* / %` or shifts, no file or socket builtins, and no struct or array values. It does support `+`/`-`, unary operators, `sizeof`, and straight-line user-function calls.
- There is no borrow checker or lifetime inference by design. `move` and arena expiry are enforced; plain pointer copies are not tracked. Safety comes from deterministic regions and explicit ownership, not compiler analysis.

These limits are documented with workarounds in the relevant chapters. They are the current edge of the implementation, not a promise of the final language.

---

## Security

E// compiles and runs native code and is not a sandbox. See [`SECURITY.md`](SECURITY.md) for the memory-safety model, threat models for untrusted `.ess`/`.essb` input, and private vulnerability reporting.

---

<details>
<summary><strong>Status</strong></summary>

- **CI Pipeline:** (Github) <a href="https://github.com/AndresDev859674/e-lang/actions/workflows/main.yml"><img alt="Build Status" src="https://shields.io/github/actions/workflow/status/AndresDev859674/e-lang/main.yml?branch=master&style=flat&labelColor=111111&logo=github&logoColor=grey"></a>
- **Static Security Analysis:** (Github:CodeQL) <a href="https://github.com/AndresDev859674/e-lang/actions/workflows/github-code-scanning/codeql"><img alt="Build Status" src="https://shields.io/github/actions/workflow/status/AndresDev859674/e-lang/github-code-scanning/codeql?branch=master&label=CodeQL&style=flat&labelColor=111111&logo=github&logoColor=grey"></a>
- **Arch Linux Package:** <a href="https://aur.archlinux.org/packages/essc-git"><img alt="Build Status" src="https://shields.io/aur/version/essc-git?style=flat&labelColor=111111&color=grey&logo=archlinux&logoColor=1793D1"></a>
- **Releases & Nightly Builds:** (Github) <a href="https://github.com/AndresDev859674/e-lang/releases"><img alt="Build Status" src="https://shields.io/github/v/release/AndresDev859674/e-lang?include_prereleases&style=flat&label=release&labelColor=111111&color=grey&logo=github&logoColor=grey"></a>
- **Compiler Architecture:** 12 native targets (`x86_64`, `x86_32`, `x86_16`, `arm32`, `riscv64`, `win32`/`win64`, `mips32`/`64`, `ppc32`/`64`) + portable stack bytecode VM (`essvm`)

</details>

---

## License

E// is distributed under the **BSD 2-Clause License**. You may use, modify, embed, and redistribute it, including in proprietary projects, provided the copyright notice and license text are retained.

Copyright (c) 2026, E// (e-lang) authors. See [`LICENSE`](LICENSE) for the full text.

```
SPDX-License-Identifier: BSD-2-Clause
```

### READ THIS!!!
> This project might not have much of a future, but I want to say that I know it's vibe-coded, so feel free to attack me and all that, but the truth is I'm putting my own spin into it, and I know that using a programming language is incredibly complicated, but honestly, this programming language was my idea to sell my struggles with C++ and other languages, and also because Rust is still cumbersome and its compiler is even worse, so I prefer to create my own language, even if it's very early. I've also decided that my programming language should be serious and not so vibe-coded, but it will still be vibe-coded, but I also want to move away from AI-slop, I don't like slop either.
