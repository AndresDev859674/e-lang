# Security Policy

E// is a native systems toolchain: an E//C bootstrap compiler (`essc`), a
self-hosted compiler (`src_ess/`), and a bytecode interpreter (`essvm`). This
document describes its security model, the input it trusts, and how to report a
problem.

## Supported versions

Security fixes are applied to the current `master` branch and the latest tagged
release. Older snapshots are unsupported.

## Reporting a vulnerability

**Do not open a public issue for a security bug.** Report it privately to the
maintainer, **AndresDev859674**, through GitHub at
<https://github.com/AndresDev859674> using private vulnerability reporting (the
repository's **Security and quality** tab) or a direct message.

Please include:

- the affected component (`essc`, `essvm`, `src_ess/`, or the generated runtime);
- a minimal reproducer (`.ess` or `.essb`) and the command used;
- host details (OS, architecture, compiler/assembler versions);
- expected versus observed behaviour, and any crash or sanitizer output.

Allow time for a fix before public disclosure.

## Trust model

E// is **not a sandbox**. It produces and runs native x86-64 code, and `@low`
code is allowed to touch hardware directly. The security work is about keeping
the *toolchain* from corrupting its own memory while processing untrusted input,
not about making arbitrary E// programs safe to run.

| Input | Assumption | Enforced |
| --- | --- | --- |
| `.ess` source | Untrusted | Lexer/parser bounds, literal overflow checks, fixed analysis tables (128 symbols, 32 scopes, 64 arenas) produce diagnostics instead of silent aliasing. |
| Generated native binary | Untrusted unless you trust the source | Arena allocation is bounds-checked (`ess_arena_overflow`). Pointer indexing and arithmetic are **unchecked by design**. |
| `.essb` bytecode | Untrusted | Magic/version, instruction/string counts, and string lengths are validated against the file size. Slot indices, arena indexing, and `sys_write` buffers are bounds-checked. |
| Link step | Local paths | `nasm`/`ld` arguments are single-quoted for `/bin/sh`, including embedded quotes. |

### Memory-safety model

- **Arenas and sessions** are contiguous regions with deterministic
  scope-exit cleanup. Allocation checks that `used + size` fits in the region
  without wrapping; overflow terminates the program with exit code 1.
- **Ownership** is checked at compile time: use-after-move, double move, and
  escaping arena pointers are rejected. Aliasing is still possible through
  copies, and the language does not try to prevent it.
- **Native indexing** (`p[i]`, pointer arithmetic, inline `asm`, `raw`, and
  `opbin`) is deliberately unchecked. It is the programmer's responsibility,
  exactly as in assembly.
- **E//VM** is a bounded interpreter, not a privilege boundary. Indexed
  loads/stores must fall inside a live arena, and writes to stdout/stderr must
  fall inside a live arena or not cross a string literal's end. The VM does not
  limit CPU time, arena size, or output volume.

## Threat models

### 1. Compiling untrusted `.ess`

The compiler must not crash or corrupt memory on malformed source. A source file
can request arbitrary machine code through `asm`, `raw`, and `opbin`; compiling
such a file is safe, but **running the resulting binary executes that code with
your privileges**. Build untrusted projects inside a container, VM, or other
isolation boundary.

### 2. Running untrusted native E// programs

The generated binary has no runtime checks around explicit pointer indexing and
can issue raw syscalls. Treat it like any native binary of unknown provenance.
Do not run it on a host you care about without isolation.

### 3. Loading a malformed `.essb`

`bytecode_read` and `vm_run` are written to reject truncated, oversized, or
out-of-range input with a diagnostic instead of reading or writing outside the
loaded file, a live arena, or a string literal. The interpreter still runs in
the caller's process, so apply OS resource limits (`ulimit`, `timeout`, cgroups)
when evaluating hostile bytecode.

## Out of scope

- Programs that intentionally access hardware, ports, or raw memory.
- Denial of service caused by running code without CPU, memory, or output limits.
- Trust in a prebuilt `essc`/`essvm` binary obtained from an untrusted source.
- Missing language features or performance characteristics.

## Known deliberate limitations

- Native pointer indexing and arithmetic are unchecked.
- `.essb` uses the host byte order and accepts only format version 1.
- The bytecode backend supports a subset of the language; unsupported programs
  are rejected at compile time.
