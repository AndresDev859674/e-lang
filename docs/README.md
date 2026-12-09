# E// Documentation

This directory is the knowledge base for the E// programming language and its toolchain. It documents what the current implementation actually does, with examples that compile and run in this repository.

If you are new to E//, read the chapters in order. If you are looking for something specific, use the map below.

## Reading paths

### “I want to write a program”

1. [`01-PHILOSOPHY.md`](01-PHILOSOPHY.md) — why E// is so small and direct.
2. [`02-GETTING-STARTED.md`](02-GETTING-STARTED.md) — build and run your first program.
3. [`03-SYNTAX-AND-TYPES.md`](03-SYNTAX-AND-TYPES.md) — the complete language surface.
4. [`04-MEMORY-AND-ARENAS.md`](04-MEMORY-AND-ARENAS.md) — allocate and release memory.
5. [`05-OWNERSHIP-SYSTEM.md`](05-OWNERSHIP-SYSTEM.md) — moves and compile-time safety.
6. [`06-HARDWARE-AND-BINARY.md`](06-HARDWARE-AND-BINARY.md) — registers, raw opcodes, inline assembly, bitstructs.
7. [`07-ENDIANNESS.md`](07-ENDIANNESS.md) — byte order on the wire and in memory.
8. [`08-SYSCALLS-AND-ABI.md`](08-SYSCALLS-AND-ABI.md) — files, processes, and TCP.

### “I want to understand or extend the compiler”

1. [`09-COMPILER-INTERNALS.md`](09-COMPILER-INTERNALS.md) — lexer → parser → analyzer → codegen.
2. [`10-SELF-HOSTING.md`](10-SELF-HOSTING.md) — the E//-written bootstrap compiler.
3. [`11-EVM-BYTECODE.md`](11-EVM-BYTECODE.md) — the portable bytecode format and VM.
4. [`12-PORTING-GUIDE.md`](12-PORTING-GUIDE.md) — adding a backend, OS, or object format.

## Chapter map

| Chapter | Level | Key topics |
| --- | --- | --- |
| [`01-PHILOSOPHY.md`](01-PHILOSOPHY.md) | Concept | General-purpose hybrid design, zero bloat, bare-metal control, anti-Cargo pragmatism. |
| [`02-GETTING-STARTED.md`](02-GETTING-STARTED.md) | Beginner | Dependencies, `make`, CLI, first program, test targets. |
| [`03-SYNTAX-AND-TYPES.md`](03-SYNTAX-AND-TYPES.md) | Reference | Grammar, precedence, types, statements, expressions, builtins, limitations. |
| [`04-MEMORY-AND-ARENAS.md`](04-MEMORY-AND-ARENAS.md) | Core | `arena`, `alloc`, mmap/munmap, nesting, overflow, generated assembly. |
| [`05-OWNERSHIP-SYSTEM.md`](05-OWNERSHIP-SYSTEM.md) | Core | `move`, diagnostics, arena lifetimes, what is and is not checked. |
| [`06-HARDWARE-AND-BINARY.md`](06-HARDWARE-AND-BINARY.md) | Advanced | `raw`, `opbin`, `asm`, `reg`, bitstructs, exact byte output. |
| [`07-ENDIANNESS.md`](07-ENDIANNESS.md) | Advanced | `be_*`/`le_*`, `@endian`, `--endian`, `rol`/`bswap`, VM behavior. |
| [`08-SYSCALLS-AND-ABI.md`](08-SYSCALLS-AND-ABI.md) | Advanced | `_start`, syscall numbers, helpers, `sys_run`, sockets. |
| [`09-COMPILER-INTERNALS.md`](09-COMPILER-INTERNALS.md) | Internals | Modules, AST, slot assignment, stack frames, codegen patterns. |
| [`10-SELF-HOSTING.md`](10-SELF-HOSTING.md) | Internals | Stage 1/2 bootstrap, embedded NASM, what “self-hosted” covers. |
| [`11-EVM-BYTECODE.md`](11-EVM-BYTECODE.md) | Internals | `.essb` layout, opcodes, VM loop, supported subset. |
| [`12-PORTING-GUIDE.md`](12-PORTING-GUIDE.md) | Contributor | Platform layer, architecture backends, object formats, checklists. |

## Conventions

- Code blocks marked `ess` are E// source.
- Code blocks marked `nasm` are generated assembly, copied from `--emit-asm` output.
- Code blocks marked `console` show commands and real output.
- “Currently” means the state of the code in this repository, not a roadmap item.
- Limits are documented as limits. If a feature is missing, the text says so and, where possible, shows the workaround.

## Verifying the documentation

Every chapter that makes behavioural claims can be checked from the repository root:

```console
$ make clean && make all
$ make test
$ make test-advanced
```

`make test` covers core language, memory, ownership, hardware, VM, and bootstrap checks. `make test-advanced` covers the endianness, ELF reader, benchmark, and TCP echo examples. If a snippet in these docs disagrees with the code, the code and the tests are the source of truth.

## License

The documentation and the implementation are distributed under the GNU General Public License, version 3.0. See [`../LICENSE`](../LICENSE).
