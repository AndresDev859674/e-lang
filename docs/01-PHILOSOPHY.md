# 01 — Philosophy

E// is a systems language for people who want the machine to stay visible.

It is not a general-purpose application language with a systems mode. It is a small language built around a small toolchain, with a memory model that can be explained on one page and output that can be read without a decompiler. The file extension is `.ess`.

## 1. IBM PC-class efficiency

The original design target is an IBM PC class of efficiency: a compiler that is fast, tiny, and works in a memory budget measured in hundreds of kilobytes, not gigabytes.

That target produces concrete constraints:

- **Single-pass style compilation.** Lexing, parsing, analysis, and code generation are separate simple stages over an in-memory AST. There is no optimization pipeline, no intermediate representation graph, and no whole-program solver.
- **Textual output.** The native backend writes NASM assembly. `nasm` assembles it, `ld` links it. You can inspect the entire program between compilation and execution.
- **No runtime.** The generated binary starts at `_start`, calls `main`, and exits through `exit_group`. There is no libc, no startup object, no dynamic loader dependency, and no allocator unless you ask for an arena.
- **Small artifacts.** On the current tree:

  | Artifact | Size |
  | --- | --- |
  | `essc` | 105,200 bytes |
  | `essvm` | 25,800 bytes |
  | self-hosted stage 2 | 11,920 bytes |
  | `hello` native binary | 9,744 bytes |
  | `hello` bytecode | 342 bytes |

- **Fast feedback.** A full `hello` compile, including `nasm` and `ld`, takes roughly 12.6–13.3 ms on the development machine. The frontend alone (`--emit-bytecode`) takes roughly 1.0–1.5 ms.

These numbers are measurements, not slogans. They will vary with the host, but they explain the shape of the design: every stage is small enough to keep in your head.

## 2. Zero bloat, including zero hidden control flow

A language can be small in syntax and still be enormous in behaviour. E// tries to avoid that by making the runtime explicit:

```ess
fn main() -> u64 {
    arena 4096 {
        let buf: ptr<u8> = alloc(16);
        buf[0] = 0xFF;
    } // munmap(base, 4096) is emitted here
    ret 0;
}
```

There is no garbage collector deciding when to pause, no finalizer, and no hidden reference count. An arena is a region. `alloc` bumps an offset. The closing brace calls `ess_arena_destroy`, which invokes `munmap`. If the bump would exceed the region, the generated code jumps to `ess_arena_overflow`, which exits with status 1.

The same philosophy applies to expressions. The code generator does not silently introduce runtime helpers for arithmetic. A two-operand add becomes:

```nasm
mov rax, rbx
push rax
mov rax, 1
mov r11, rax
pop rax
add rax, r11
mov rbx, rax
```

This is not the shortest possible instruction sequence. It is a direct, predictable sequence with a visible stack discipline. The goal is inspectability first, and instruction count second.

## 3. Pragmatic, non-annoying diagnostics

E// deliberately does **not** error on:

- unused variables,
- implicit integer widening or narrowing,
- raw address assignments such as `let vga: ptr<u16> = 0xB8000;`,
- assigning a `u64` where a `u32` was declared,
- using a register-bound variable in ordinary expressions,
- inline assembly that the language cannot type-check.

The compiler **does** stop compilation on violations that would otherwise produce undefined behaviour at the language level:

- use after `move`,
- moving the same value twice,
- using an arena pointer after its arena scope has closed,
- calling `alloc` outside an arena,
- malformed byte literals, unknown registers, unknown struct names, or wrong builtin arity.

Diagnostics are short and one line:

```console
$ ./essc examples/fail_move.ess -o build/fail_move
essc: examples/fail_move.ess: line 6: use of moved 'buf'
$ ./essc examples/fail_scope.ess -o build/fail_scope
essc: examples/fail_scope.ess: line 6: arena pointer 'p' out of scope
```

This is the anti-Cargo stance: the compiler is a tool, not a supervisor. It should not turn a valid systems program into a negotiation. Trust the programmer with the machine; enforce the invariants the language actually promises.

## 4. Memory is deterministic by construction

E// has three storage classes, and all three are visible:

| Storage | Lifetime | Release |
| --- | --- | --- |
| Stack slots | lexical scope | `add rsp, N` at scope exit |
| Register binding | lexical scope | no stack slot; the physical register is reused |
| Arena region | lexical arena scope | `munmap(base, capacity)` at scope exit |

A pointer allocated from an arena is tracked by the analyzer with the arena's identity. Once the arena scope closes, the name is marked expired and any later reference is an error. This is not a full lifetime type system; it is a direct check for the most common escape.

`move` is deliberately narrow. It marks a symbol moved and rejects later references. It does not attempt alias analysis, borrow inference, or copy elision. `send_buffer` is the ownership sink used by the tests; it emits no machine code. The goal is to make ownership transfer explicit where the programmer writes it, not to infer an ownership graph.

## 5. Hardware is part of the language

Most languages treat byte order, exact instruction bytes, and registers as library or compiler details. E// exposes them:

```ess
@endian(big)
bitstruct NetHeader {
    src_port: u16;
    dst_port: u16;
    length: u32;
}

fn hardware_ops() -> u64 {
    reg rbx counter: u64 = 0;
    counter = counter + 1;

    let port: ptr<be_u16> = 0x4000;
    port[0] = 8080;

    raw {
        0b10010000,   // NOP
        0xCC          // INT3
    }

    asm {
        "cli"
        "hlt"
    }
    ret 0;
}
```

Bit order is defined: in a big-endian bitstruct, the first field occupies the most significant bits; in a little-endian bitstruct, it occupies the least significant bits. Padding fields are zero-filled. Packing is pure integer shifting and masking, visible in the generated assembly.

The example above is illustrative: `cli` and `hlt` are privileged instructions and will fault in a normal user-space process. The runnable hardware example in this repository is `examples/hw_test.ess`, which uses safe instructions and verifies exact output bytes.

This closeness has a cost: the programmer is responsible for address validity, pointer arithmetic, calling conventions inside `asm`, and register conflicts. E// does not pretend otherwise. The next chapter sets up the toolchain; the language reference states the rules explicitly.

## 6. Portability without a portable runtime

The compiler is split so that the language and the x86-64 backend never hard-code an operating system:

- `codegen_x86_64.c` emits instructions and calls named helpers.
- `platform.h` declares the helper emitters and the assemble/link hook.
- `platform_linux.c` owns Linux syscall numbers, `_start`, `mmap`, sockets, and process creation.

A freestanding or Windows platform layer can implement the same hooks without touching the parser or analyzer. The E//VM takes a different route: it interprets a compact bytecode with a fixed slot file and its own arena bookkeeping, so programs that fit the bytecode subset can run without native code generation.

This is “portable” in the honest sense: the language core is portable, the native backend is currently x86-64, and the VM is the escape hatch for a smaller, portable subset.

## 7. What E// refuses to become

E// is not trying to win a feature checklist. The following are explicitly out of scope for the current design:

- a package manager or dependency resolver,
- a build manifest language,
- a macro system,
- a borrow checker with lifetime inference,
- a garbage collector,
- an optimizer that hides memory traffic,
- a stable ABI for libraries.

Those are reasonable features for other languages. Adding them here would violate the size and predictability constraints that make E// useful. The project grows by making the existing layers more capable — more syscalls, more architectures, a richer bit layout model — not by wrapping the language in a platform.

## 8. The contract

In one paragraph: E// gives you explicit memory regions, explicit ownership transfer, explicit byte order, explicit instruction bytes, and a toolchain small enough to audit. In exchange, it expects you to know what a pointer is, to keep track of your arenas, and to read the assembly when it matters. That is the trade. The rest of this documentation is the detail behind it.
