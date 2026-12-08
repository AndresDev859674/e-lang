# Contributing to E//

Thank you for helping improve **E//**! This project is built around extreme efficiency, zero hidden bloat, explicit hardware control, and universal portability across architectures and operating systems.

By contributing, you agree to abide by the [Code of Conduct](CODE_OF_CONDUCT.md) and license your contributions under the **GNU General Public License v3.0 (GPL-3.0)** (see [LICENSE](LICENSE)).

## Core Design Principles

Before submitting code or opening a pull request, please ensure your changes align with E//'s architecture:

1. **Strict C99 Compliance:** The primary compiler (`essc`) and bytecode VM (`essvm`) in `src/` are written in strict **C99** as our permanent, rock-solid source of truth. All C code must compile cleanly with `gcc -std=c99 -Wall -Wextra -pedantic` with zero warnings and zero external dependencies.
2. **IBM PC Class Efficiency (Zero Bloat):** Keep compilation fast, single-pass (or minimal-pass), and lightweight enough to run on constrained hardware. Avoid heavy abstractions, complex build systems, or hidden runtimes.
3. **Pragmatic Philosophy (Anti-Cargo):** E// trusts the systems programmer. Do not add pedantic errors for unused variables or direct hardware pointer assignments (`let vga: ptr<u16> = 0xB8000;`). Only block compilation on genuine memory-safety or boundary violations (use-after-move, out-of-scope Arenas/Sessions, or `@high` constructs inside `@low` contexts). Keep error messages short and one-line.
4. **Universal & OS-Agnostic Architecture:** E// is designed to target multiple architectures (`x86-64`, `x86-16` Real Mode, `ARM`, `RISC-V`) and environments (Linux, Windows, and *bare-metal* freestanding OSDev). Never hardcode OS-specific syscalls or executable formats inside the lexer, parser, AST, or analyzer; isolate platform logic inside dedicated platform layers (`platform.h`).
5. **Clean Code Comments:** Comments in `src/`, `examples/`, and `docs/` must strictly explain technical behavior, hardware details, or language semantics. Never include meta-comments referencing development phases, timelines, or AI prompts.

## Building & Testing

While the initial native codegen backend targets x86-64 with NASM, the core C99 toolchain builds anywhere with a standard C99 compiler and GNU Make:

```sh
# Build the compiler and bytecode VM
make clean && make

# Run core verification tests
make test

# Run advanced systems, endianness, and hybrid tests
make test-advanced
```

## Submitting Changes

1. **Keep Patches Focused:** Small, well-tested changes are much easier to review than massive rewrites.
2. **Add Verification Tests:** Every new language feature or bug fix must include a working `.ess` test file in `examples/` (and negative compile-time error tests in `tests/` where applicable).
3. **Update Documentation:** If you change syntax, memory semantics, or hardware capabilities, update the relevant guide inside `docs/`.
4. **Clean Commits:** Do not commit compiled binaries (`essc`, `essvm`) or temporary artifacts inside `build/`.
5. **Pull Requests:** Open your pull request against `master` with a clear explanation of **what changed**, **why**, and the test commands you ran to verify it.
