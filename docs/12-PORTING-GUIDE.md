# 12 — Porting Guide

E// keeps OS and object-format details behind `src/platform.h`, and keeps the front end independent of the target. The native code generator is still x86-64-specific, so adding a new architecture means adding a backend, not just a platform file. This chapter describes the current boundaries and a concrete checklist.

## 1. Current targets

| Target | Status | Object format | Toolchain |
| --- | --- | --- | --- |
| x86-64 Linux | implemented | ELF64 static executable | `nasm -f elf64` + `ld` |
| E// bytecode | implemented (subset) | raw `.essb` | built into `essc` / `essvm` |
| x86-16 real mode / `.COM` / boot sector | not implemented | flat binary or `.COM` | planned |
| x86-32 | not implemented | ELF32 | planned |
| arm32 | not implemented | ELF32 / raw | planned |
| riscv64 | not implemented | ELF64 / raw | planned |
| freestanding (no OS) | not implemented | linker-defined | planned |

The compiler itself is hosted C99 and can run on any POSIX-like host with a C compiler. The *generated* programs are what the target table describes.

## 2. The platform boundary

`src/platform.h` is the contract:

```c
void platform_emit_program_entry(FILE *out, const char *entry_label);
void platform_emit_exit_helper(FILE *out);
void platform_emit_write_helper(FILE *out);
void platform_emit_io_helpers(FILE *out);
void platform_emit_net_helpers(FILE *out);
void platform_emit_process_helpers(FILE *out);
void platform_emit_arena_helpers(FILE *out);
int platform_assemble_and_link(const char *asm_path, const char *obj_path,
                               const char *exe_path);
```

Responsibilities:

- **`platform_emit_program_entry`** defines the process entry symbol, captures `argc`/`argv` if the ABI provides them, calls `main`, and passes its return value to the exit helper.
- **`platform_emit_exit_helper`** terminates the process or target.
- **`platform_emit_write_helper`** implements `sys_write`.
- **`platform_emit_io_helpers`** implements `sys_open`, `sys_read`, `sys_close`.
- **`platform_emit_net_helpers`** implements socket, bind, listen, accept, setsockopt.
- **`platform_emit_process_helpers`** implements `sys_run`.
- **`platform_emit_arena_helpers`** implements `ess_arena_create`, `ess_arena_destroy`, and `ess_arena_overflow`.
- **`platform_assemble_and_link`** turns the emitted text into a target artifact.

The x86-64 backend calls every emitter unconditionally at the end of code generation. A new platform must therefore define **all** helper labels, even if some are stubs that trap or return an error. Otherwise the assembler fails on an undefined symbol.

The front end (lexer, parser, analyzer, AST, bytecode) contains no syscall numbers and no assembly syntax. `main.c` selects the native backend directly today, so there is no `--target` flag yet; adding one is part of the port.

## 3. What is target-independent

- Tokens, AST, scopes, symbol resolution, moves, arena expiry.
- Integer widths and bitstruct field widths in the AST.
- Declared byte order (`ENDIAN_BIG`, `ENDIAN_LITTLE`, `ENDIAN_DEFAULT`) and `@endian`.
- String storage and the `Program.strings` table.
- Slot numbering assigned by the analyzer.
- The bytecode instruction set and `.essb` reader/writer (modulo host endianness).

The analyzer assigns slots but does not know their physical size. It computes stack reservations in multiples of 16 bytes, which is an x86-64 convention; a new backend may ignore those numbers and define its own frame layout.

## 4. What is x86-64-specific

The current native implementation bakes in:

- **64-bit slots.** `[rbp - 8*(slot+1)]`, `mov rax, [rbp-...]`, 64-bit arithmetic.
- **A stack frame.** `push rbp; mov rbp, rsp; sub rsp, N`, with 16-byte alignment.
- **Fixed scratch registers.** `rax` accumulator, `r11` right operand, `rdx` index, `rcx` shifts, `r10` store address.
- **x86 instruction selection.** `bswap`, `rol`, `setl`, `div`, `imul`, `shr`.
- **Physical register names.** The analyzer's `is_register()` accepts `rax`…`r15`, and `reg` declarations use those names literally.
- **x86 opcode names.** `opbin nop/int3/hlt/...` maps to x86 bytes; `raw` emits bytes verbatim.
- **NASM syntax.** The output is NASM, not GAS or a custom assembler format.
- **ELF64.** `nasm -f elf64` and `ld` with `_start`.
- **Little-endian host assumption.** `endian_needs_swap()` returns true only for big-endian declared values:

  ```c
  static int endian_needs_swap(int endian, int width)
  {
      return endian == ENDIAN_BIG && width > 8; /* host is little-endian */
  }
  ```

A port must address each of these explicitly.

## 5. Adding a native backend

### Step 1 — Define the target ABI

Write down:

- word size and pointer width (16/32/64),
- endianness of the target,
- register set and calling convention,
- stack growth direction and alignment,
- syscall or firmware interface,
- object format and entry symbol.

For a 16-bit target, pointer width 16 (or 20-bit segmented addressing) conflicts with the AST's 64-bit `long long` constants and 64-bit slots. You will need a backend-specific value model, not a mechanical translation.

### Step 2 — Add a code generator

Create `src/codegen_<arch>.c` and `.h` with the same shape as `codegen_x86_64`:

```c
int codegen_<arch>(FILE *out, const Program *program, char *err, size_t err_size);
```

It should:

1. Emit string data in the target's format.
2. Emit the entry sequence via `platform_emit_program_entry`.
3. Walk `Program.functions` and emit each function.
4. Implement `Stmt` kinds: let, reg, assign, index store, call, ret, block, arena, raw, asm, if, while.
5. Implement `Expr` kinds: int, string, ident, index, alloc, move, binary, bitpack, builtin.
6. Apply byte order at the correct boundaries.
7. Emit all platform helpers.

Reuse the analyzer. Do not duplicate name resolution or ownership checks.

If the target has no physical registers matching the x86 names, either:

- reject `reg` declarations in the backend with a clear error, or
- make `is_register()` target-aware and define a per-target register table.

The current analyzer accepts x86 names unconditionally, so a non-x86 backend must validate or translate them itself.

### Step 3 — Add a platform layer

Create `src/platform_<target>.c` implementing every function in `platform.h`.

A minimal freestanding example:

```c
void platform_emit_program_entry(FILE *out, const char *entry_label)
{
    fprintf(out, "global _start\n_start:\n");
    fprintf(out, "    call %s\n", entry_label);
    fprintf(out, "    jmp ess_exit\n");
}

void platform_emit_exit_helper(FILE *out)
{
    fprintf(out, "ess_exit:\n");
    fprintf(out, "    cli\n.hang:\n");
    fprintf(out, "    hlt\n");
    fprintf(out, "    jmp .hang\n");
}

void platform_emit_write_helper(FILE *out)
{
    /* Map sys_write to a UART, framebuffer, or BIOS teletype. */
    fprintf(out, "ess_sys_write:\n");
    fprintf(out, "    ; target-specific output\n");
    fprintf(out, "    ret\n");
}
```

The other helpers can be stubs if the language surface does not use them, but they must exist. For example, `sys_open` on bare metal could return `-1`:

```nasm
ess_sys_open:
    mov rax, -1
    ret
```

Arenas on bare metal cannot use `mmap`. Use a static region:

```nasm
section .bss
ess_heap: resb 65536
ess_heap_used: resq 1
```

and make `ess_arena_create` return `ess_heap` while ignoring the requested size, or maintain a simple bump allocator inside the static region. `ess_arena_destroy` becomes a no-op or resets the bump pointer. Document the capacity semantics; they will differ from Linux.

### Step 4 — Wire the compiler

`main.c` currently does:

```c
asm_path = with_suffix(output, ".asm");
obj_path = with_suffix(output, ".o");
asm_file = fopen(asm_path, "w");
codegen_x86_64(asm_file, program, err, sizeof(err));
...
linked = platform_assemble_and_link(asm_path, obj_path, output);
```

Add a target selector, for example `--target=x86_64-linux`, `--target=x86_16`, `--target=riscv64`, and dispatch to the right codegen and platform. Keep `--emit-asm`, `--emit-bytecode`, and `--vm` behavior intact.

### Step 5 — Extend the build

The Makefile currently compiles every `src/*.c` into `essc` except `essvm.c`. A multi-target compiler needs either:

- compile-time selection (`-DESSTARGET_X86_64`) with conditional sources, or
- runtime dispatch with all backends linked in.

The latter is simpler for development and larger in binary size. Keep the VM target separate; `essvm` must remain independent of the front end.

### Step 6 — Define the object/link step

`platform_assemble_and_link()` owns the toolchain. Examples:

| Target | Assemble | Link / finalize |
| --- | --- | --- |
| x86-64 ELF | `nasm -f elf64 out.asm -o out.o` | `ld out.o -o out` |
| x86-32 ELF | `nasm -f elf32 out.asm -o out.o` | `ld -m elf_i386 out.o -o out` |
| x86-16 flat binary | `nasm -f bin out.asm -o out` | none |
| x86-16 `.COM` | `nasm -f bin` with `org 0x100` | none |
| boot sector | `nasm -f bin` with `org 0x7C00`, 512-byte padding | none |
| ARM32 | target assembler, e.g. `arm-none-eabi-as` | `arm-none-eabi-ld` with linker script |
| RISC-V 64 | `riscv64-linux-gnu-as` or `clang -c` | `ld.lld` / `riscv64-linux-gnu-ld` |

For flat binaries, ignore `obj_path` or delete it. For firmware, use a linker script to place `.text` at the load address and define the entry symbol. For Linux on another architecture, keep ELF but change the syscall instruction and numbers.

### Step 7 — Test exact behavior

At minimum:

- Compile and run `examples/hello.ess`, check stdout and exit 0.
- Compile `examples/arena_test.ess`, check the five lines.
- Compile `examples/ownership_test.ess`, check `OK` / `ok`.
- Reject `examples/fail_move.ess` and `examples/fail_scope.ess` with one-line diagnostics.
- Compile `examples/hw_test.ess` and compare exact bytes if the target has equivalent raw opcodes.
- Compile `examples/endian_test.ess` and check `be_*`/`le_*` memory order.
- Run the bytecode tests unchanged; the VM should not depend on the native target.
- If the target has no sockets, skip `net_echo.ess` or stub it explicitly.

Add a make target that exercises the new backend, and keep the existing x86-64 targets green.

## 6. Porting the bytecode VM

The VM is mostly portable C99, but not entirely:

- Slots are `long long`; assume 64-bit two's complement.
- `as_bytes()` casts integers to pointers; pointer width must be at least the target's address width.
- `OP_WRITE` uses `fwrite`, so no raw syscalls.
- `bytecode_write`/`bytecode_read` use `fwrite`/`fread` on host scalars. The `.essb` format is host-endian. Cross-endian files are not compatible.
- `load_host`/`store_host` explicitly build little-endian values, independent of host endianness, for typed pointer access.
- `essvm.c` uses only `stdio.h` and the VM modules; it does not link the compiler.

Porting the VM to a 32-bit host requires checking that slot values used as pointers fit and that `long long` is 64-bit (it is on all common C99 compilers, but verify).

## 7. Porting the compiler host

The compiler is hosted C99. To build it on a new host:

- Ensure `gcc`/`clang` supports C99 and `-std=c99 -Wall -Wextra -pedantic`.
- Provide `nasm` and `ld` for the target, or change `platform_assemble_and_link`.
- Check `system()` behavior and shell quoting; the current link command is not shell-safe for arbitrary paths.
- If the host is big-endian, `endian_needs_swap()` is wrong and must be inverted. The AST/analyzer side is unaffected.
- The `.essb` writer is host-endian; decide whether to standardize on little-endian before shipping bytecode across hosts.

## 8. Freestanding checklist

Bare-metal targets need more than a different assembler:

- [ ] Define the entry point and load address.
- [ ] Decide how `argc`/`argv` work. If there is no process argv, make `argc()` return 0 and `argv(n)` return 0, or reject those builtins.
- [ ] Replace `ess_exit` with a halt loop, reset, or firmware call.
- [ ] Replace `ess_sys_write` with UART, framebuffer, or BIOS output.
- [ ] Stub or implement `sys_open`, `sys_read`, `sys_close`, `sys_run`, and the socket helpers.
- [ ] Replace `mmap`/`munmap` arenas with a static region or a firmware allocator.
- [ ] Define alignment and stack setup in the entry code.
- [ ] Decide whether `raw`, `opbin`, and `asm` are meaningful; they are target-specific by definition.
- [ ] Add a linker script or flat-binary padding rule.
- [ ] Test on an emulator (QEMU, Bochs, etc.) before hardware.

The current `platform.h` comment says the parser, AST, analyzer, and x86-64 code generator never emit system calls or choose an object format; keep that property in new backends. Syscall numbers and object formats belong in the platform layer.

## 9. Endianness when porting

The model is:

- The **AST** records the declared byte order, not a host order.
- The **analyzer** resolves `ENDIAN_DEFAULT` to the program default (`--endian`).
- The **backend** decides whether a swap is needed for its target.
- The **platform** provides the swap instructions if the backend cannot emit them directly.

On a little-endian target, a big-endian declared value needs a swap and a little-endian one does not. On a big-endian target, the rule inverts. The current x86-64 backend hard-codes the little-endian rule. A new backend must derive it from the target, not copy the constant.

For 16-bit targets, `rol ax, 8` is a two-byte swap; for 32-bit, `bswap`/`rev`; for 64-bit, `bswap`/`rev`. Some targets have byte-reverse instructions only for certain widths; fall back to shifts and masks rather than assuming.

## 10. Common porting mistakes

- **Assuming 64-bit pointers.** The AST stores 64-bit constants; a 16-bit target needs truncation rules and a documented address model.
- **Reusing x86 register names.** `reg rax x: u64` will not work on ARM; validate or translate.
- **Emitting all helpers.** The x86-64 backend always calls every platform emitter. A new platform must define all labels.
- **Forgetting stack alignment.** The current frame convention assumes 16-byte alignment; a new ABI may require 8 or 4.
- **Mixing host and target endianness.** The compiler's own `long long` layout is not the target's memory order.
- **Using `system()` unquoted.** Paths with spaces break the link step today; a port should use an argv-based spawn or quote carefully.
- **Changing the analyzer for one backend.** Keep semantic checks shared so all targets reject the same programs.
- **Forgetting the bytecode tests.** The VM should remain independent of native codegen; run its tests after every front-end change.

## 11. Suggested order of work

1. **Freestanding x86-64**: keep the existing codegen, replace the platform layer with a halt loop and a static arena. This validates the boundary without touching instruction selection.
2. **x86-32**: adapt the existing codegen to 32-bit registers and `int 0x80`; reuse most of the instruction selection.
3. **x86-16**: write a new backend with a 16-bit value model and flat-binary output.
4. **ARM32 / RISC-V**: write new backends; do not try to share x86 instruction selection.
5. **VM**: keep the bytecode backend architecture-neutral and use it as a cross-check for front-end behavior.

Each step should end with a compiling, running `.ess` example and a make target, consistent with the project rule that every feature is verified.

## 12. Next

Return to the documentation index at [README.md](README.md), or review the language reference in [03-SYNTAX-AND-TYPES.md](03-SYNTAX-AND-TYPES.md).
