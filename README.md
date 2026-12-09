<div align="center">

<img src="https://raw.githubusercontent.com/AndresDev859674/e-lang/refs/heads/master/assets/logo.svg" width="180" alt="E//">

# E// (`.ess`)

**A small, brutally direct systems programming language that compiles to x86, ARM, and RISC-V assembly — no runtime, no libc, no build system, no ceremony.**

<p align="center">
  <img src="https://shields.io/badge/release-0.2.0-46B884?style=flat&labelColor=111111"></a>
  <a href="LICENSE"><img alt="License: GPL v3" src="https://shields.io/badge/license-GPL%20v3-46B884?style=flat&labelColor=111111"></a>
</p>

</div>

> [!NOTE]
> This programming language is still VERY EARLY and not as advanced as C, so don't expect it to take us that long to reach version 1.0.

E// is built around a single idea: a systems programmer should be able to see, and control, exactly what the machine does. Source compiles to target-specific assembly (NASM or GNU as), the assembler and linker produce an ELF or flat binary, and the program talks to the kernel, firmware, or UART directly. There is no garbage collector, no hidden allocator, and no C runtime in the output.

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

## Why E// exists

E// targets the IBM PC class of efficiency: a tiny, fast, single-pass toolchain that stays understandable and fits comfortably on constrained hardware. The design constraints are deliberate:

- **Zero bloat.** The multi-target C99 compiler is about 240 KB; the bytecode VM stays about 26 KB. Programs link no libc.
- **Zero GC and zero hidden allocation.** Memory comes from arenas, is owned explicitly, and is released deterministically at scope exit.
- **No heavy build system.** One command compiles a program: `essc input.ess -o output`.
- **Hardware is first-class.** Raw bytes, inline NASM, explicit register binding, bit-exact structs, and native byte-order swaps are language features.
- **Pragmatic diagnostics.** The compiler does not nag about unused variables, widening, or raw addresses. It only stops on real memory-safety violations such as use-after-move or escaping arena pointers.

Read the full rationale in [`docs/01-PHILOSOPHY.md`](docs/01-PHILOSOPHY.md).

---

## Quick start

### Requirements

- A POSIX-like host with `gcc` (strict C99), `nasm`, and `ld`
- Optional cross-toolchains for other targets: `arm-none-eabi-as`/`ld`, `riscv64-elf-as`/`ld` (or `riscv64-linux-gnu-*`)
- Optional `qemu-system-arm`, `qemu-system-riscv64`, and `qemu-system-i386` for cross-target runtime checks
- Python 3 only for the optional TCP integration test

### Build

```console
$ make            # builds ./essc and ./essvm
$ make test       # language, memory, ownership, hardware, VM, bootstrap
$ make test-advanced  # advanced: ELF reader, endianness, benchmark, TCP echo
$ make test-cross     # all --target backends, boot sector, ARM/RISC-V UART
```

### Compile and run

```console
$ ./essc examples/hello.ess -o build/hello
$ ./build/hello
Hello World!
```

### CLI

```text
usage: essc <input.ess> [-o output] [--target=<name>] [--endian=little|big] [--org=addr] [--boot] [--emit-asm | --emit-bytecode | --vm]
```

| Flag | Meaning |
| --- | --- |
| `-o <path>` | Output path. Defaults to the input name without `.ess`. |
| `--target=<name>` | Backend/object format (see the target table below). Default `x86_64-linux`. |
| `--endian=little` | Default byte order for unannotated multi-byte values (native default). |
| `--endian=big` | Default byte order for unannotated multi-byte values. |
| `--org=<addr>` | x86-16 load address; default `0x100` (`.COM`) or `0x7C00` with `--boot`. |
| `--boot` | x86-16: pad to 512 bytes and append the `55 AA` boot signature. |
| `--emit-asm` | Keep the generated `<output>.asm` next to the executable. |
| `--emit-bytecode` | Write an `.essb` bytecode file instead of a native binary. |
| `--vm` | Compile to bytecode and execute it immediately. |

```console
$ ./essc examples/hello.ess --emit-asm -o build/hello   # keep build/hello.asm
$ ./essc --target=x86_32 examples/hello.ess -o build/hello32
$ ./essc --target=x86_16 --boot examples/boot_ibm_pc.ess -o build/boot.bin
$ ./essc --target=arm32 examples/bare_arm32.ess -o build/bare_arm32
$ ./essc --target=riscv64 examples/bare_riscv64.ess -o build/bare_riscv64
$ ./essc examples/vm_test.ess --emit-bytecode -o build/vm_test.essb
$ ./essvm build/vm_test.essb
```

### Targets

| `--target` | Output | Syscalls / firmware | Notes |
| --- | --- | --- | --- |
| `x86_64-linux` (default) | ELF64 | Linux `syscall` | Full language, including `str`/`vec<T>`, sockets, and `sys_run`. |
| `x86_64-freestanding` | ELF64 | Port 0xE9 debug output; `cli; hlt` exit | Static `.bss` arena; full language. |
| `x86_32` | ELF32 | `int 0x80` | 32-bit registers; static arena; no session-backed `str`/`vec<T>`. |
| `x86_16` | Flat binary | BIOS `int 10h` teletype; `int 20h`/halt exit | 16-bit values, `.COM` or boot sector. |
| `arm32` | ELF32 @ `0x10000` | PL011 UART0 MMIO | GNU as; `rev` swaps; `arm-none-eabi-*`. |
| `riscv64` | ELF64 @ `0x80000000` | NS16550 UART MMIO | GNU as; shift/mask swaps; `riscv64-elf-*`. |

`--emit-asm` works for every target even when its cross-assembler is absent. Bytecode (`--emit-bytecode`, `--vm`) ignores `--target`. See [`docs/12-PORTING-GUIDE.md`](docs/12-PORTING-GUIDE.md) for ABI and toolchain details.

---

## Verified feature matrix

Everything below is exercised by `make test` and `make test-advanced` in this repository.

| Area | What works today |
| --- | --- |
| **Arenas** | `arena N { ... }`; bump allocation with `alloc(n)`; automatic `munmap` at scope exit; nested arenas; per-connection arenas in loops. |
| **Ownership** | `move x` transfers a value; any later use or second move is a compile-time error. `send_buffer(x)` is the ownership sink. |
| **Scopes** | Nested `{ ... }` blocks, lexical shadowing, deterministic stack release and arena teardown. |
| **Types** | `u1`…`u64`, `bin<N>`, `ptr<T>`, `be_u16/32/64`, `le_u16/32/64`. |
| **Bit-exact layouts** | `bitstruct` with arbitrary field widths and `pad: N;` zero padding, packed with `bitpack(...)`. |
| **Hardware** | `raw { 0b…, 0x… }` emits exact bytes; `opbin` emits known opcodes; `asm { "..." }` emits verbatim NASM. |
| **Registers** | `reg rax name: u64 = value;` binds a variable to a physical register; the accepted names follow the selected `--target` (`r0`/`s2` on ARM/RISC-V, `ax`/`si` on x86-16). |
| **Targets** | Six native backends selected by `--target`; x86-16 boot sectors, ARM/RISC-V bare-metal UART output, and freestanding arenas are verified by `make test-cross`. |
| **Endianness** | Explicit `be_*`/`le_*` types, `@endian(big|little)` bitstructs, and `--endian=big` producing `rol`/`bswap` at storage boundaries. |
| **Control flow** | `if`/`else`, `while`, comparisons, arithmetic (`+ - * / %`), shifts and bitwise operators (`<< >> & | ^`). |
| **Syscalls** | `sys_write`, `sys_open`, `sys_read`, `sys_close`, `sys_run`, `argc`, `argv`, `rdtsc`, and TCP: `sys_socket`, `sys_bind`, `sys_listen`, `sys_accept`, `sys_setsockopt`. |
| **E//VM** | Portable stack-machine bytecode (`.essb`) executed by `essvm`; arenas, indexed memory, strings, `sys_write`, `+`/`-`, and bit packing. |
| **Self-hosting bootstrap** | `make bootstrap`: the C compiler builds an E//-written stage 1, which emits an independent stage 2 compiler that compiles `hello.ess`. Stage 2 is a string-literal subset compiler, not a full self-host; see [`docs/10-SELF-HOSTING.md`](docs/10-SELF-HOSTING.md). |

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
| `examples/boot_ibm_pc.ess` | x86-16 boot sector, BIOS text | 512 bytes, `55 AA` signature |
| `examples/bare_arm32.ess` | ARM32 UART + static arena + `rev16` | `ARM32 bare metal` under QEMU |
| `examples/bare_riscv64.ess` | RISC-V UART + arena + byte-reverse loop | `RISC-V bare metal` under QEMU |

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
```

---

## Language at a glance

```ess
// A bit-exact network header, big-endian on the wire.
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

The full language surface — including the current gaps — is documented in [`docs/03-SYNTAX-AND-TYPES.md`](docs/03-SYNTAX-AND-TYPES.md).

---

## Toolchain performance

Measured on the development machine with the current tree (`make all` first, then repeated runs):

| Measurement | Result |
| --- | --- |
| `essc examples/hello.ess -o …` (full compile + NASM + LD) | **~12.6–13.3 ms** |
| Same command, frontend only (`--emit-bytecode`) | **~1.0–1.5 ms** |
| `essc examples/endian_test.ess` (full) | **~28–33 ms** |
| `essc` binary (all six backends linked) | **~240,000 bytes** |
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
│   ├── lexer.c              # tokens, literals, comments
│   ├── parser.c             # grammar, types, statements, @endian
│   ├── analyzer.c           # symbols, scopes, arenas, moves, arity
│   ├── codegen_x86_64.c     # x86-64 NASM backend (Linux + freestanding)
│   ├── codegen_x86_32.c     # x86-32 NASM backend
│   ├── codegen_x86_16.c     # 16-bit real-mode flat-binary backend
│   ├── codegen_arm32.c      # ARMv7 GNU-as backend
│   ├── codegen_riscv64.c    # RISC-V 64 GNU-as backend
│   ├── codegen_bytecode.c   # portable bytecode backend
│   ├── bytecode.c           # .essb reader/writer
│   ├── vm.c                 # E//VM interpreter
│   ├── target.c             # --target table and register validation data
│   ├── platform.c           # runtime platform-layer dispatcher
│   ├── platform_linux.c     # Linux x86-64 ABI and syscall helpers
│   ├── platform_freestanding.c # x86-64 halt loop + static arena
│   ├── platform_x86_32.c    # int 0x80 syscall layer
│   ├── platform_x86_16.c    # BIOS teletype + flat binary layout
│   ├── platform_arm32.c     # PL011 UART + linker setup
│   ├── platform_riscv64.c   # NS16550 UART + linker setup
│   └── main.c               # CLI and pipeline
├── src_ess/essc.ess         # self-hosted bootstrap compiler written in E//
├── examples/                # positive, negative, hardware, network examples
├── tests/                   # negative tests and the TCP test client
├── docs/                    # the knowledge base
├── Makefile
├── LICENSE                  # GNU GPL v3.0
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
| [`docs/README.md`](docs/README.md) | Documentation map and reading paths. |
| [`docs/01-PHILOSOPHY.md`](docs/01-PHILOSOPHY.md) | Zero-bloat design, IBM PC-class targets, and the anti-Cargo stance. |
| [`docs/02-GETTING-STARTED.md`](docs/02-GETTING-STARTED.md) | Install, build, first program, CLI, tests, troubleshooting. |
| [`docs/03-SYNTAX-AND-TYPES.md`](docs/03-SYNTAX-AND-TYPES.md) | Complete grammar, operators, types, statements, builtins, and gaps. |
| [`docs/04-MEMORY-AND-ARENAS.md`](docs/04-MEMORY-AND-ARENAS.md) | Arena allocation, scope teardown, overflow, and generated assembly. |
| [`docs/05-OWNERSHIP-SYSTEM.md`](docs/05-OWNERSHIP-SYSTEM.md) | `move`, use-after-move diagnostics, lifetime rules, and limits. |
| [`docs/06-HARDWARE-AND-BINARY.md`](docs/06-HARDWARE-AND-BINARY.md) | `raw`, `opbin`, `asm`, register binding, bitstructs, exact bytes. |
| [`docs/07-ENDIANNESS.md`](docs/07-ENDIANNESS.md) | `be_*`/`le_*`, `@endian`, `--endian`, `bswap`, VM behavior. |
| [`docs/08-SYSCALLS-AND-ABI.md`](docs/08-SYSCALLS-AND-ABI.md) | Process entry, syscall table, helper ABI, `sys_run`, TCP. |
| [`docs/09-COMPILER-INTERNALS.md`](docs/09-COMPILER-INTERNALS.md) | Pipeline, AST, slots, stack layout, codegen, diagnostics. |
| [`docs/10-SELF-HOSTING.md`](docs/10-SELF-HOSTING.md) | The bootstrap chain, what stage 2 really is, and its limits. |
| [`docs/11-EVM-BYTECODE.md`](docs/11-EVM-BYTECODE.md) | `.essb` format, opcode table, VM semantics, supported subset. |
| [`docs/12-PORTING-GUIDE.md`](docs/12-PORTING-GUIDE.md) | Adding an architecture, OS, or object format. |

---

## What E// does not have (yet)

Honesty is part of the design. The current implementation is intentionally small:

- No user-defined function parameters, calls, or recursion. Only `main` is invoked; extra `fn` bodies are emitted but not callable.
- No general structs or arrays. `bitstruct` only packs fields into a single integer.
- No unary minus, `!`, or `~`. Use `0 - x` for negation.
- No casts, character literals, floating point, or string interpolation.
- Native pointer indexing is a **byte offset**, not an element offset: for `ptr<u32> p`, a native backend's `p[1]` addresses `base + 1` with a four-byte access width. The bytecode VM instead scales the index by the element size, so the same expression addresses `base + 4` there.
- Comparisons are signed (`setl`/`setg`), while division is unsigned (`div`).
- Scalar `be_*`/`le_*` slot swaps are native-only; the VM applies byte order for typed pointer loads/stores.
- The bytecode backend supports straight-line code only: no `if`/`while`, no `* / %` or shifts, and no file or socket builtins.
- There is no borrow checker. `move` and arena expiry are enforced; plain pointer copies are not tracked.

These limits are documented with workarounds in the relevant chapters. They are the current edge of the implementation, not a promise of the final language.

---

## Security

E// compiles and runs native code and is not a sandbox. See [`SECURITY.md`](SECURITY.md) for the memory-safety model, threat models for untrusted `.ess`/`.essb` input, and private vulnerability reporting.

---

## License

E// is free software: you can redistribute it and/or modify it under the terms of the **GNU General Public License, version 3.0**, as published by the Free Software Foundation.

This program is distributed in the hope that it will be useful, but **WITHOUT ANY WARRANTY**; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See [`LICENSE`](LICENSE) for the full text.

```
SPDX-License-Identifier: GPL-3.0-only
```

### READ THIS!!!
> This project might not have much of a future, but I want to say that I know it's vibe-coded, so feel free to attack me and all that, but the truth is I'm putting my own spin into it, and I know that using a programming language is incredibly complicated, but honestly, this programming language was my idea to sell my struggles with C++ and other languages, and also because Rust is still cumbersome and its compiler is even worse, so I prefer to create my own language, even if it's very early. I've also decided that my programming language should be serious and not so vibe-coded, but it will still be vibe-coded, but I also want to move away from AI-slop, I don't like slop either.
