---
name: add-language-feature
description: Checklist and workflow for adding or changing an E// language feature across lexer, parser, AST, analyzer, bytecode VM, all seven native codegen backends (12 targets), the in-process x86-64/PE writer (-nn), Makefile tests, and documentation.
---

# Adding a language feature to E//

E// compiles through a linear pipeline with multiple backends. A feature is not
done until the front end, analyzer, bytecode VM, every native backend, the `-nn`
direct encoder, tests, and docs are updated consistently.

## 0. Scope first

Decide explicitly which layers the feature touches:

- Syntax/token only (keyword, operator, literal, annotation).
- Type/expression/statement semantics (types, slots, aggregates, control flow).
- Target-independent lowering (analyzer slot layout, ownership/lifetime rules,
  `@low` vs `@high` restrictions, builtin arity).
- Bytecode support (`.essb` + VM) — required for normal language features; VM
  may reject unsupported constructs only if the CLI/analyzer already rejects
  them with a clear message.
- Native codegen on all 12 targets via 7 files; `x86_64` serves
  `x86_64-linux`, `x86_64-freestanding`, and `win64` (MS ABI), `x86_32` serves
  `x86_32` and `win32`, `mips` serves `mips32`/`mips64`, `ppc` serves
  `ppc32`/`ppc64`.
- Direct emitter `src/codegen/emit_x86_64_bin.c` (`-nn` / `--no-nasm`, only
  `x86_64-linux` and `win64`). If the generated instruction sequence needs a
  mnemonic/encoding the emitter does not know, either teach it or return a
  precise error; never let `-nn` silently mis-encode.
- X86-16 is a 16-bit value model with strict limits (reject wider memory
  access with a one-line error); ARM/RISC-V/MIPS/PPC have feature limits
  (e.g. high-level sessions/str/vec and net/process helpers not supported on
  non-x86-64). Follow existing diagnostic patterns instead of claiming support.

Read before editing: `src/frontend/ast.h`, `src/frontend/lexer.c`,
`src/frontend/parser.c`, `src/frontend/analyzer.c`, `src/vm/bytecode.h`,
`src/codegen/codegen_*.c`, `src/codegen/emit_x86_64_bin.c`, `Makefile`,
`docs/03-SYNTAX-AND-TYPES.rst`, `docs/11-EVM-BYTECODE.rst`, and
`docs/12-PORTING-GUIDE.rst`.

## 1. Frontend (`src/frontend/`)

- `lexer.c` / `lexer.h`:
  - Add keywords to the keyword table if needed; add token kinds to `lexer.h`.
  - Handle literals/escapes/comments/line tracking; keep error text formatted
    as `line N: ...`.
- `ast.h` / `ast.c`:
  - Extend `TokenKind`, `TypeKind`, `StmtKind`, `ExprKind`, enums/unions and
    constructors in `ast.c`.
  - Add destructor/free logic for heap-owned names/children; keep AST ownership
    deterministic and leak-free.
- `parser.c`:
  - Update grammar functions and precedence (prefix unary binds above `*`;
    postfix field/index/call chaining; statement terminators `;`).
  - Parse `@endian(...)`, attributes, `use`, `extern fn`, `const`/`enum`,
    `struct`/`bitstruct`, `switch`, `arena`/`session`, `raw`/`asm`/`reg`
    consistently with existing forms.
  - Emit one-line diagnostics with accurate line numbers; recover/clean up
    without leaking partial AST nodes.
- `analyzer.c`:
  - Resolve types, symbols, scopes, shadowing, function parameters/calls
    (forward + recursive), const/enum evaluation, struct/array layout and
    alignment, `sizeof`, field/index lvalues, decay where applicable.
  - Maintain analyzer slot assignment (`Function::stack_bytes`, block slot
    allocation) so every expression/statement has valid slots; never alias
    nested scopes, arenas, sessions, parameters, or temporaries.
  - Enforce ownership/lifetime rules (`move`, use-after-move, arena pointer
    escape, session lifetime), register-binding restrictions
    (`target_valid_register`), builtin arity, and `@low`/`@high` boundaries.
  - Parity with `--target`: reject unsupported target combinations with a clear
    one-line diagnostic rather than generating bad assembly.
  - Update `Function`/`Program` metadata consumed by all backends and the
    bytecode emitter.

## 2. Bytecode and VM (`src/vm/` + `src/codegen/codegen_bytecode.c`)

- Add opcode(s) in `src/vm/bytecode.h` (document the a/b/c/d operand meaning;
  keep the fixed 4-operand 64-bit instruction shape and `.essb` `"ESSB"`
  format versioning in mind).
- Emit them from `src/codegen/codegen_bytecode.c`; keep `main` first at pc 0,
  function call fixups, and `OP_FRET`/`OP_RET` semantics intact.
- Implement execution in `src/vm/vm.c`: operand validation, slot bounds,
  endian-aware indexed load/store, string/arena/session handling, call-frame
  snapshots, error formatting into `err`/`err_size`.
- Update `docs/11-EVM-BYTECODE.rst` opcode/format documentation.
- Test both `./essc --vm examples/<test>.ess` and
  `./essc --emit-bytecode -o build/x.essb examples/<test>.ess && ./essvm build/x.essb`.

## 3. Native backends (all 7 files, 12 targets)

Update every backend even if the feature lowers to a no-op or a rejected
diagnostic; divergence between backends is a bug. Backends:

| File | Targets | Notes |
| --- | --- | --- |
| `src/codegen/codegen_x86_64.c` | `x86_64-linux`, `x86_64-freestanding`, `win64` | `ms_abi` flag affects arg regs/shadow space; System V for E// user calls (`rdi,rsi,rdx,rcx,r8,r9`), MS x64 on win64 (`rcx,rdx,r8,r9` + 32-byte shadow) |
| `src/codegen/codegen_x86_32.c` | `x86_32`, `win32` | stack-passed args, result in `eax`; win32 entry `_main`/stdcall API wrappers |
| `src/codegen/codegen_x86_16.c` | `x86_16` | 16-bit words, `.COM`/boot sector, reject >16-bit memory accesses |
| `src/codegen/codegen_arm32.c` | `arm32` | AAPCS `r0-r3`, result `r0`, `r11` frame pointer, PL011 |
| `src/codegen/codegen_riscv64.c` | `riscv64` | `a0-a7` args, result `a0`, `s0` frame pointer, UART |
| `src/codegen/codegen_mips.c` | `mips32`, `mips64` | `$a0-$a3`, result `$v0`, big-endian, fill delay slots with `nop`, `.set noreorder` |
| `src/codegen/codegen_ppc.c` | `ppc32`, `ppc64` | `r3-r10` args, result `r3`, big-endian, r31 frame pointer, `mflr`/`mtlr` |

Per-backend checklist:

- Validate/precheck expression or statement (`check_expr`/`check_stmt`) with
  error strings early where the backend cannot represent it.
- Emit correct loads/stores of the right width and signedness; keep slots
  consistent with `slot_offset` and target slot bytes
  (`target_slot_bytes`: 2 for x86_16, 4 for x86_32/win32/mips32/ppc32, 8 else).
- Handle byte order: explicit `be_*`/`le_*`, `@endian`, and `--endian` swap at
  storage boundaries using the target's native order and instructions
  (`bswap`, `rol`, `rev`, `shl/and/or`, MIPS/PPC helpers).
- Respect calling convention/frame layout and callee-saved/scratch register
  choices; keep outgoing frames aligned (16 bytes where ABI requires).
- Emit helper calls with the backend's ABI; don't assume x86-64 register names.
- Preserve target-specific limits (`-nn` not supported elsewhere, win32/win64 PE
  helpers, bare-metal unsupported syscalls returning `-1`).
- Test `--emit-asm` for each target; run `make test-cross` where tools exist.

## 4. Direct x86-64 binary emitter (`-nn`)

`src/codegen/emit_x86_64_bin.c` parses the x86-64 NASM output and writes ELF64
(`x86_64-linux`) or PE32+ (`win64`) without NASM/linker.

- If the feature emits new instruction forms, add parsing/encoding support in
  the operand/instruction emitters (`asm_mov`, `asm_lea`, `asm_alu`, shifts,
  branches, `setcc`, `imul`, etc. as appropriate) with REX/ModRM/SIB and
  fixup handling.
- Keep imports/relocations/PE writer behavior aligned with `pe_linker.c`
  expectations (`kernel32.dll` imports, PE32+ headers, `fchmod` executable bit
  for ELF).
- Any unsupported mnemonic must produce a clear error from `emit_x86_64_bin`,
  not corrupt output. For targets other than `x86_64-linux`/`win64`, `-nn` must
  still fail with:
  `... only supported for x86_64-linux and win64`.
- Extend `make test-no-nasm` to cover a representative new-feature program.

## 5. Tests (`Makefile`, `examples/`, `tests/`)

- Add a positive example under `examples/` that exercises the feature end to
  end and prints observable output (so runtime checks can compare it).
- Add negative cases under `tests/` (and a `fail_*.ess` example if that's the
  established pattern) for diagnostics, ownership/lifetime violations,
  arity/type errors, `@low`/`@high` rejection, or unsupported-target errors.
- Wire coverage into the right `Makefile` target (`test-apps`, `test-comments`,
  `test-use`, `test-extern`, `test-no-nasm`, `test-targets`, etc.) and ensure
  `make test` covers the feature. For cross-backend features add/update a
  `test-*-cross` target (`test-structs-cross`, `test-switch-cross` patterns).
- Prefer exact expected-output comparisons (grep/diff) and explicit exit-code
  checks; keep tests portable and skip gracefully when optional QEMU/Wine/SDL
  is absent.
- Include bytecode (`--vm`/`essvm`), native (`x86_64-linux`), `-nn`, and
  cross-target `--emit-asm`/link checks when the feature spans them.

## 6. Documentation

- Update `docs/03-SYNTAX-AND-TYPES.rst` grammar/types/precedence/limitations.
- Update the relevant chapter: `04-MEMORY-AND-ARENAS.rst`,
  `05-OWNERSHIP-SYSTEM.rst`, `06-HARDWARE-AND-BINARY.rst`,
  `07-ENDIANNESS.rst`, `08-SYSCALLS-AND-ABI.rst`,
  `09-COMPILER-INTERNALS.rst`, `10-SELF-HOSTING.rst`,
  `11-EVM-BYTECODE.rst`, `12-PORTING-GUIDE.rst`.
- Update `README.md` feature/CLI/status claims if user-visible.
- Keep RST conventions (title underlines/overlines, `.. code-block:: ess`,
  double-backtick literals, no Markdown syntax).
- If the bootstrap subset in `src_ess/essc.ess` must compile the feature,
  update it too and keep `make bootstrap` passing.

## 7. Verify before finishing

```console
make clean && make && make test
make test-cross          # if codegen/ABI/platform changed
make test-no-nasm        # if x86-64 codegen or -nn changed
make test-advanced       # if endianness/net/benchmark behavior changed
./essc --vm examples/<new>.ess
./essc --emit-bytecode -o build/<new>.essb examples/<new>.ess && ./essvm build/<new>.essb
./essc examples/<new>.ess --emit-asm -o build/<new> && ./build/<new>
```

Check for zero compiler warnings (`-std=c99 -Wall -Wextra -pedantic`), no new
host/libc dependencies in emitted programs, and `git status` free of generated
artifacts.
